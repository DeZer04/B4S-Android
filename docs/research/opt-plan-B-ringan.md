# Rencana B: game lebih ringan (beban CPU dan GPU), 2026-12-07

Penulis: planner B (fokus beban CPU/GPU mentah). Planner A memegang stutter dan frame pacing.
Semua angka punya sumber (file + baris, atau log + angka). Tebakan ditandai **(dugaan)**.
Hasil uji HP hari ini ada di §3 (run `20261207-pb-*`).

Singkatan:
- **GpuComm** = thread perintah GPU (`shadPS4:GpuComm`: baca PM4 + `Rasterizer::Draw`).
- **Recorder** = `bb:VkRecorder` (merekam perintah Vulkan, `vkQueueSubmit`).
- **Draw prep** = `bb:DrawPrep0-3` + `bb:DrawScan` (menyiapkan draw di depan GpuComm, SCHED_IDLE).
- **SR60** = Super Ringan dengan `B4S_FPS_LIMIT=60` (tempat potongan CPU terlihat sebagai fps di Poco).
- "ms/frame" dari baris `CPU per frame (B4S_CPU_STATS ...)`: "ms di CPU + ms menunggu CPU".

---

## 1. Ke mana waktu frame pergi, per kelas HP

### 1.1 Ringkasan

| Kelas | HP (log) | fps battle | Batasnya | Angka kunci |
|---|---|---|---|---|
| Adreno 6xx | Poco X3 NFC (618), Poco F4 (650) | 618: 27-29 (batas 30, Ringan tanpa bayangan); 650: 26-30 (Kualitas/Tinggi) | CPU + panas | 650: GpuComm 14-20 µs/draw, **draw prep 25-34 ms/frame (20-26 µs/draw)**, 3.4-3.6 core sibuk |
| Adreno 7xx | Poco X6 (710), Redmi Note 13 Pro (710), Poco F4 GT (730) | X6: Kualitas 26-29, Ringan/SR 30 (batas 30), SR60 37-42 | X6 Kualitas: GPU (33-36 ms). X6 Ringan/SR60: **4 core besar penuh** | X6 SR60: semua thread 78 ms CPU + 69 ms antre per frame; 730: 30 fps Seimbang, 10-14 µs/draw |
| Adreno 8xx | Xiaomi 15 (830) | 30 (batas 30); batas 60: 28-35 pada 1.765-1.804 draw | **Penempatan thread**: 2 core prime saja, clock 1,0-1,7 GHz | GpuComm 4,5-5 µs/draw; proses hanya 1,8-1,9 core sibuk, 2,3-5,2 thread antre |
| Mali Valhall | Helio G99 (G57), D8200 (G610), G100 (G615), D9500 (G925) | G57: 10,6-18; G610: ~40 (batas 60); G615: 25-30; G925: 46,6 | G57: **GPU/driver** (`vkQueueSubmit` 39-54 ms/frame). G615: CPU. G610/G925: cukup | G57: GpuComm 17-34 µs/draw; draw prep antre 120-185 ms/frame |
| Mali Bifrost | S10+ (G76), Helio G88/MT6769 (G52) | 2-10 (game 30-70 % kecepatan) | **GPU/driver + memori** | `vkQueueSubmit` 64-96 ms/frame; RSS sampai 4,2 GB |

Sumber tabel:
- Poco X6: `F:\log sumeragi\tester\_PERFORMA_LENGKAP.md` baris 18-109 (92 run) dan log `build/phone-logs/20261207-*/game.log`.
- Tester: tabel per HP di `_PERFORMA_LENGKAP.md` baris 145-336, `_BENCHMARK.md` baris 11-31, dan baris `Frame stats`/`CPU per frame`/`Submit:` di game.log/game-prev.log dalam zip (dibaca dengan Python zipfile).

### 1.2 Poco X6 (Adreno 710), build dev36-dev41, Osaka, pemain diam

**Beban CPU per frame (ms di CPU + ms antre), median 10 baris terakhir per run:**

| Run | fps | GpuComm | Recorder | Copies | Draw prep | Game main | Game jobs | Semua | Core sibuk / antre |
|---|---|---|---|---|---|---|---|---|---|
| Kualitas, batas 30 (`d39-smoke`, dev41) | 28,9 | 24,6+1,7 (15,5 µs/draw) | 16,9+6,0 | 4,7+5,7 | 15,7+28,1 | 16,2+11,0 | 18,4+29,5 | 122,3+102,8 | 3,50 / 2,96 |
| Ringan, batas 30 (`rel-ringan`, dev41) | 30,0 | 18,8+2,3 | 11,1+5,3 | 3,2+3,2 | 12,5+26,5 | 13,5+8,8 | 14,6+23,4 | 92,5+83,9 | 2,77 / 2,51 |
| SR, batas 30 (`rel-sring`, dev41) | 30,0 | 17,9+2,1 (15,0 µs/draw) | 10,5+4,9 | 2,7+3,0 | 11,5+24,8 | 13,1+7,9 | 14,5+21,5 | 88,5+78,6 | 2,67 / 2,35 |
| SR60 lean (`cd-sr-lean`/`lean2`, dev36) | 42,5-42,8 | 15,6+1,5 (13,0 µs/draw, idle 25 %) | 10,3+4,3 | 2,9+3,3 | 10,4+20,6 | 11,8+6,8 | 12,8+20,6 | 78,3+69,4 | 3,33 / 2,97 |

**Yang dibaca dari tabel:**
- Proses memakai **403 % satu core, 94 % di core besar** (`20261207-cd-sr-lean/threads.txt`). Core besar 3,69-3,72 dari 4 sibuk sepanjang run (`cd-sr-lean/sysstat-summary.txt`).
- Di SR60, GpuComm **menganggur 25 %** dan GPU hanya ~18 ms/frame (`map-effects-cost.md` baris 12-14: Super Ringan 18,1 ms). Jadi yang membatasi SR60 bukan GpuComm dan bukan GPU. Yang membatasi: **game main dan job thread yang antre CPU** (main 6,8 ms antre, jobs 20,6 ms antre per frame).
- Bukti: paket "lean" (stream reuse, slot 2048, REC_DEDUP, crumb/16) memotong copies 8,7→2,9 ms dan GpuComm 18,4→15,6 ms, dan SR60 naik **37,3/39,2 → 42,5/42,8 fps** (`_PERFORMA_LENGKAP.md` baris 92-95). Setiap ms CPU yang dibuang dari core besar jadi fps di SR60.
- **Draw prep makan 10-16 ms CPU/frame** (0,35-0,45 core). Ini sama besar dengan Recorder. Hematnya di GpuComm hanya ~4 µs per draw yang siap (`gpu-thread-cost.md` baris 59: draw tidak siap ~4 µs lebih mahal) × 77 % draw siap ≈ 3,7-4,7 ms/frame. Jadi draw prep membakar 3-4x CPU dari yang dihematnya. Dugaan ini **terbukti di §3**: tanpa draw prep CPU proses −11 %/frame dan SR60 +7 % fps.
- Draw yang siap turun dari ~100 % (dev24, latensi rendah mati: `d24-base` 100 %, `d24-vsync` 100 %) ke 77-80 % sejak latensi rendah default di dev25 (`d24-lowlat` 80,1 %, "worker not there yet" 19,8 %; GpuComm 13,9 → 16,7 µs/draw). Sumber: baris `PM4 draws` di log masing-masing run.

**GPU (batas 60, clock GPU penuh):**

| Preset | GPU ms/frame | Rincian | Sumber |
|---|---|---|---|
| Kualitas 540p | 36,0 | scene 12,5-12,7; post 10,4; pass 480x270 4,4-4,6; bayangan 2,0; motion-blur tile max 1,7 | `poco-runs-2026-12-07.md` baris 64-72 |
| Seimbang | 27,4 | | baris 53-58 |
| Ringan 480p | 21,5 | | `map-effects-cost.md` baris 12-14 |
| Super Ringan 360p | 18,1 | scene 640x360 11,5 ms (965 draw, 44 pass begin); warna-saja 3,8 ms (112 draw, **68 pass begin**); bayangan 1,6 | `20261207-sr60-super/game.log`, blok `GPU profile by target set` |
| SR tanpa bayangan | 15,7 | | `poco-runs` baris 51 |
| Kualitas, dev43 hari ini (`BB_GPU_PROFILE=2`) | 32,9 | scene 11,6 (52,8 begin); warna-saja 9,3 (64,2 begin); 480x270 4,2; bayangan 2,2; tile max 1,6 | `20261207-pb-kq-gp`, `-gp2` (§3.3) |

- ~9,3 ms geometri scene **tidak turun dengan resolusi** (535 draw: 5,17/5,29/4,96 ms di 540p/480p/360p; `map-effects-cost.md` baris 15-19). Di Adreno 710 itu biaya per draw/per vertex.
- Opsi render pass di Adreno tidak memberi apa-apa: `TU_DEBUG=sysmem` 26,1, `BB_TBR_CLEARATT` 26,2 vs 26,5 fps (`poco-runs` baris 77-85).

### 1.3 Adreno 6xx

- **Poco F4 (SD 870, Adreno 650), dev38:** GpuComm 18-21 ms/frame (14,3-16,5 µs/draw), Recorder 11-12,6 ms, **draw prep 25-34 ms/frame** (20-26 µs/draw), semua thread 117-120 ms/frame, 3,4-3,6 core sibuk (`Adreno 650 .../b4s-log-0.1.3-dev38-20261207-152208.zip` dan `-170144.zip`, game.log, baris `CPU per frame`). Draw prep adalah konsumen CPU terbesar di HP ini.
- **Poco X3 NFC (SD 732G, Adreno 618):** median battle 29/27 fps di Ringan tanpa bayangan, batas 30 (`_STATUS.txt` baris 31-33). Log tanpa `Frame stats` (statistik mati). 2x A76 + 6x A55: kelas CPU yang sama dengan Helio G99.
- **Panas:** setelah 3-6 menit clock CPU turun ke 35-52 % dan fps turun 4-10 (`_BENCHMARK.md` baris 34). Untuk kelas ini, "lebih ringan" = lebih sedikit core sibuk di batas 30.

### 1.4 Adreno 8xx (Xiaomi 15, Snapdragon 8 Elite)

- GpuComm 4,5-5 µs/draw, Recorder 3,4-8,9 µs/draw. CPU-nya cepat.
- Tetapi di batas 60 (Kustom 540p + bayangan 1024): **28-35 fps** pada 1.765-1.804 draw, GpuComm idle 64 % (`Adreno 830 .../b4s-log-0.1.3-dev38-20261207-202059.zip`).
- Baris `CPU contention` di battle: proses hanya **1,6-1,8 core berjalan, 2,3 thread antre**; JobThread antre 20 % masing-masing; core besar dibatasi **1.017-1.689 MHz** (dari 4.320) (game.log baris 1225-1245 di zip itu).
- Penyebab (terbukti dari log + kode, sebagian **dugaan**):
  - `fast cores: 2 (cpus 6-7 ...); kept on them: shadPS4:GpuComm,bb:VkRecorder,main,rendering` (game-prev.log baris 5). Klaster 6 core (3,53 GHz) adalah "klaster paling lambat", jadi tidak ada perluasan ke klaster tengah (`runtime/b4s/thread_placement.c` baris 209) dan tidak ada rencana "narrow" (batas 2.200 MHz, baris 157-160).
  - `main` dikunci ke cpu 6-7 (baris 111), lalu thread game dibuat (baris 118+). Thread Linux mewarisi mask afinitas pembuatnya; runtime tidak memasang afinitas guest di Android (`runtime/pcport/runtime_thread.c` baris 4, 678-680). Jadi JobThread dan teman-temannya ikut terkunci di 2 core prime **(dugaan kuat; cocok dengan 1,8 core sibuk + 2,3 antre di HP 8 core)**.

### 1.5 Mali Valhall

- **Helio G99 (Mali-G57 MC2, PanVK faux123), dev40:** battle 10,6-17,9 fps. `Submit:` `vkQueueSubmit 40,51 ms (max 58,81)`; recorder: `commands 6,7 ms, ordered tasks 41,7 ms (submissions 41,4 ms)` (zip `b4s-log-0.1.3-dev40-20261207-192842.zip`, game.log baris 286). Recorder menghabiskan ~40 ms/frame di dalam `vkQueueSubmit`: **GPU/driver yang membatasi** (dugaan: submit PanVK di kbase menunggu GPU).
  - CPU juga sesak: proses 2,0-2,4 core berjalan, 3,0-4,4 thread antre; GPU path antre 48-54 % dari waktu sibuknya (baris `CPU contention` baris 196, 590, 1013, 1410).
  - Penempatan: GpuComm, Recorder, main, rendering di 2 A76; copies, draw prep, JobThread, AudioOut, renderingSub di 6 A55 (game-prev.log baris 5-6).
  - Memori: Vulkan 1.702 MiB, gambar 563 MiB (game.log baris 307). PanVK menyimpan BC terdekompresi: BC1 9x, BC7 4,5x (`mali-texture-memory.md` baris 31-45).
- **Dimensity 8200 (G610):** ~40 fps di batas 60, GpuComm 12,7 µs/draw, idle 22 %, `vkQueueSubmit` 0,09 ms (zip dev40-203938). Sudah cukup.
- **Helio G100 (G615, JimVulkan r10):** 25,5 fps, GpuComm 14 µs/draw, idle 2,4 % → **CPU**. Copies 10-11 ms/frame di dev36 (sebelum lean) (zip dev36-124709).
- **Dimensity 9500 (G925):** 46,6 fps di batas 60 (`_STATUS.txt` baris 58-59).

### 1.6 Mali Bifrost

- **S10+ (G76):** battle 2-10 fps; `vkQueueSubmit` 64-96 ms/frame; GpuComm 22-32 µs/draw (zip dev38-160915, dev41-212250). Ditutup Android karena memori (RSS 4,2 GB; `_STATUS.txt` baris 68-70).
- **G52 (MT6769):** 5 fps, `vkQueueSubmit` 79,9 ms; sound 109-154 ms/frame karena fps sangat rendah (zip dew dev36-105212).
- Kelas ini dibatasi GPU dan driver. Potongan CPU tidak akan terasa.

---

## 2. Daftar perubahan berperingkat

Cara ukur standar di Poco (semua run lewat `battle_bench.sh`, apps tertutup, urutan A B A B):

```sh
b() { FORCE=1 SYSSTAT=1 SERIAL=<ip:port> bash tools/phone/battle_bench.sh "$@"; }
S="B4S_PRESET=superringan B4S_FPS_LIMIT=60"   # CPU: fps bergerak di sini
K="B4S_PRESET=kualitas B4S_FPS_LIMIT=60"      # GPU: Kualitas dibatasi GPU (33-36 ms)
```

Baca: `CPU per frame` (ms per thread-grup, "core sibuk"), `Frame stats` (µs/draw, idle), `PM4 draws` (draw siap %), `GPU profile by target set` (dengan `BB_GPU_PROFILE=2`), `threads.txt`, `thermal.txt`.

Gain ditulis per kelas: **A6** (Adreno 6xx), **A7** (Adreno 7xx), **A8** (Adreno 8xx), **MV** (Mali Valhall), **MB** (Mali Bifrost).

### 2.1 Quick wins (≤ 1 hari, sebagian cukup env/launcher)

| # | Perubahan | File / fungsi | Gain (terukur atau dugaan) | Risiko | Ukur di Poco |
|---|---|---|---|---|---|
| **Q1** | **Draw prep mati secara default** (`BB_PREP_WORKERS=0`). Worker draw prep membakar CPU lebih banyak dari yang dihematnya. | Launcher: `GameActivity.prepareEnvironment()` `setenv("BB_PREP_WORKERS","0")` sebelum env.txt (env.txt tetap menang), atau `vk_draw_prep.cpp` `DefaultWorkerCount()` baris 71-78 → 0. `Enabled()` = worker ≠ 0, jadi seluruh jalur mati bersih. | **Terukur (Poco, §3):** SR60 **+7 % fps** (42,55 → 45,7), CPU proses **−11 %/frame**; Kualitas fps sama (28,5 → 28,9), CPU **−9,5 %/frame**; SR batas 30 CPU −5 % (−0,13 core). GpuComm +2,2 µs/draw. **Dugaan per kelas:** A6 (SD870: draw prep 25-34 ms/frame) hemat terbesar; A8 (draw prep 7-12 ms/frame) hemat kecil; MV G99 (hanya **13,8 %** draw siap di battle, 174 baris `PM4 draws`) draw prep hampir tak berguna; G615 (49,5 % siap, GpuComm idle 2,4 %) bisa rugi sedikit; A6 SD870 69,4 % siap; A8 91,6 % siap | rendah: cache saja, gambar tidak berubah; satu-satunya risiko HP yang GpuComm-nya penuh (G615): tester A/B | sudah: `pb-sr-*`, `pb-sr30-*`, `pb-kq-*`. Tester G615/G99: env.txt `BB_PREP_WORKERS=0` vs tanpa |
| **Q2** | **Penempatan thread di HP dengan 2 core "cepat" dan klaster lain yang juga cepat** (8 Elite: 2x 4,32 + 6x 3,53 GHz). Jangan kunci ke 2 core prime saja; thread game jangan mewarisi kunci `main`. | `runtime/b4s/thread_placement.c` `init()` (baris ~190-215; `DEFAULT_THREADS` baris 54): bila klaster paling lambat > `B4S_BUDGET_SLOW_MHZ` (2.200) → "kept" = semua CPU (atau matikan); plus afinitas penuh untuk thread guest saat dibuat (`runtime/pcport/runtime_thread.c`, awal thread) | A8: sekarang 1,6-1,8 core berjalan + 2,3 thread antre, prime cap 1,0-1,7 GHz, 28-35 fps di batas 60. **(dugaan) +20..40 % fps di batas 60**, panas tersebar | rendah | Tidak bisa di Poco (4 core cepat; HyperOS menolak afinitas setelah ~8 s, `thread-budget.md` baris 50-60). Tester 830: `B4S_BIG_THREADS=none`; baca `CPU contention` + fps |
| Q3 | **`B4S_SRT_FAST=pure` jadi default.** | `runtime/gpu/compat/srt_vm.cpp` + `srt_vm_loads.S` (sudah ada, `cpu-per-draw-plan.md` §9) | Game: **512/512 walker pure**, verify bersih (`20261207-d39-srtverify/game.log`). qemu: 1.196 → 522-539 ns/walker. **(dugaan) −0,3..−0,6 µs/draw** GpuComm. Tidak sempat diukur hari ini | rendah | `b srt-base 120 $S` vs `b srt-pure 120 $S B4S_SRT_FAST=pure`, A B A B; GpuComm µs/draw |
| Q4 | **`B4S_RECORDER_SPIN_US=0`** di HP ≤ 8 thread: recorder tidak berputar 20 µs tiap chunk. | `vk_scheduler.cpp` baris 1219-1226 | **(dugaan) −1..−3 ms CPU/frame** recorder (10-17 ms/frame sekarang), sedikit lebih banyak wake-up. Belum diukur | rendah | `$S` vs `$S B4S_RECORDER_SPIN_US=0`; "recorder" di `CPU per frame` |
| Q5 | **Profil GPU Mali pertama.** Tester G99/G615: satu run `BB_GPU_PROFILE=2 BB_TBR_STATS=1`, overlay mati. Belum ada satu pun profil GPU Mali. | env.txt tester | menentukan M3/M4/L1 untuk Mali | nol | — |
| Q6 | **Precision shader** (`B4S_SHADER_NANSAFE=rsq,minmax,clamp` + `B4S_FS_CONTRACT=1`) sebagai opsi preset, bila rambut Hanbei tetap bersih. | switch sudah ada (`shader-precision.md` §2-3) | offline: set Osaka −7,6 % instruksi, −12,7 % ALU (`shader-precision.md` baris 64). Kualitas di Poco GPU-bound (32,9 ms) → **(dugaan) −0,5..−1,5 ms GPU**. Tidak diukur hari ini (cache shader baru = kompilasi ulang saat start) | sedang: NaN/titik hitam | `$K BB_GPU_PROFILE=2` vs + switch; close-up Hanbei |

### 2.2 Menengah (≤ 1 minggu)

| # | Perubahan | File / fungsi | Gain | Risiko | Ukur |
|---|---|---|---|---|---|
| M1 | **Recorder per draw lebih murah** (8,3-9,9 µs/draw di SR60). Lewati push-descriptor/push-constant identik dengan draw sebelumnya (18-28 % draw, `gpu-thread-cost.md` tabel §3); `VkDescriptorUpdateTemplate`. | `vk_pipeline_common.cpp` `Pipeline::PushWrites` (baris 109-188) | **(dugaan) −1..−2 µs/draw** recorder = −1,2..−2,4 ms CPU/frame (A6/A7) | sedang: epoch state dinamis | `$S`: "recorder" ms/frame |
| M2 | **Upload vertex per-frame sekali di awal command buffer** (pengganti HOIST). 68,9 pass/frame di 960x540 dibuka ulang karena upload vertex (`pb-kq-gp`, baris `TBR:`). HOIST menyalin per draw: **6.316 salinan, 76,6 MB/frame**, dan gagal (§3.3). Rancangan: scanner draw prep (atau PM4 decode) sudah melihat semua draw; kumpulkan rentang vertex yang ditulis CPU, satu `vkCmdCopyBuffer` + satu barrier sebelum pass pertama. | `vk_rasterizer.cpp` `ResolveVertexBuffers`, `buffer_cache` (`ObtainReadPart`, `adreno-tbr-audit.md` baris 298-330) | A7: kecil (Turnip sudah menjalankan pass pendek di sysmem, `gpu-time.md` §3). **MV/MB: (dugaan) besar**: tiap pass di Mali = load/store tile (agy §2.2), walau Mali melewati tile kosong. Q5 dulu | sedang-tinggi: urutan tulis game vs salinan | `$K BB_TBR_STATS=1 BB_GPU_PROFILE=2`: "begun again" → ~3/frame, GPU ms tidak naik; Mali: tester |
| M3 | **Draw prep adaptif** (sisa Q1): mulai 0 worker; nyalakan 1-2 hanya bila GpuComm idle < 3 % dan fps < batas, di HP yang core lambatnya kosong. | `vk_draw_prep.cpp` `DrawPreparation` | menyelamatkan kasus G615 bila Q1 merugikan di sana | rendah | tester G615 |
| M4 | **AFBC Mali**: semua gambar warna dibuat `eStorage` + `eMutableFormat` + `eExtendedUsage` tanpa format list (`texture_cache/image.cpp` baris 41-51, 485-486). agy: ini mematikan AFBC di Mali. Di Adreno 710 **UBWC tetap aktif** (§3.3: `TU_DEBUG=noubwc` +1,8 ms GPU), jadi ini hanya untuk Mali. | `image.cpp` `ImageUsageFlags()`, flags di `Image::Image` | MV/MB **(dugaan)**; A7 nol | sedang: clear/host pass yang butuh storage | Mali tester, setelah Q5 |
| M5 | **Preset Mali Bifrost "270p"** (480x270) + tanpa bayangan + tanpa filter. | `make_patches` (preset baru), `AppFiles` | **(dugaan)** +30..60 % fps G52/G76 bila fragment yang membatasi | sedang: UI <540p | tester G76/G52 |

### 2.3 Besar

| # | Perubahan | File / fungsi | Gain | Risiko | Ukur |
|---|---|---|---|---|---|
| L1 | **BC → ASTC/ETC2/EAC di texture cache** untuk semua Mali (PanVK dan driver bawaan tidak punya BC). BC4/5 → EAC R11/RG11 (blok 1:1), BC1/3 → ETC2, BC7 → ASTC 4x4; transcode sekali (compute shader) dan simpan di disk cache (aset satu game tetap). | `texture_cache/` (`tex_mem.cpp` baris 47 sudah mendeteksi BC emulasi), jalur upload `image.cpp` | Memori gambar PanVK BC1 9x → ~1x (`mali-texture-memory.md` baris 31-45), bandwidth tekstur −4..8x. **MV/MB: gain GPU terbesar yang ada (dugaan)**; juga syarat jalur driver bawaan | tinggi: kualitas BC7/BC6H, stutter saat transcode pertama (Arm forum), disk cache | Mali tester: `vkQueueSubmit` ms/frame, Vulkan images MiB |
| L2 | **Jalur driver bawaan Mali** (r44 dan Bifrost tanpa push descriptor; semua tanpa BC). Urutan `stock-vulkan-drivers.md` baris 110-115. Deskriptor: pool per frame + update template + set cache + `UNIFORM_BUFFER_DYNAMIC` (agy §3.1); jalur heap sekarang `updateDescriptorSets` per draw di GpuComm (`vk_pipeline_common.cpp` baris 67-80, 90-104). | `vk_instance.cpp`, `vk_pipeline_common.cpp`, `vk_resource_pool.cpp` `DescriptorHeap` | belum terukur; "driver bawaan lebih cepat dari PanVK" itu dugaan (`stock-vulkan-drivers.md` baris 114-115) | tinggi | satu tester G615 (r44p1) |
| L3 | **Gabung draw (auto-instancing)** prajurit/efek identik (RPCS3 PR #16466, agy §1.2). Mengurangi jumlah draw. | PM4 → `Rasterizer::Draw` | **(dugaan)** besar di adegan ramai | tinggi | `PM4 draws`/frame |

**Urutan kerja yang saya sarankan:** Q1 (sudah terbukti, 1 baris) → Q2 (tester 830) → Q3 + Q4 (satu sesi A/B di Poco) → Q5 (data Mali) → M1 → M2/M4/L1 sesuai profil Mali.

---

## 3. Uji HP hari ini (Poco X6, `20261207-pb-*`)

**Build:** `0.1.3-dev43-menu`, versionCode 68, APK bersih dipasang ulang 22:45:12 (`lastUpdateTime`), `Patches: 46 writes` (SR 360p + cheats) di setiap run: tidak ada hook probe. Run `pb-sr-base` pertama (22:44, APK uji) dibatalkan dan diulang. Semua run: `FORCE=1 SYSSTAT=1 battle_bench.sh`, 120 s, Osaka, pemain diam. §3.1-3.2: big-core cap 2.400 MHz (kecuali `early`: rata-rata 2.342, terendah 2.112), board 34,4-38,7 °C. §3.3: lihat di sana. Total 13 run valid (+1 dibatalkan, diulang dengan label yang sama).

### 3.1 SR60: draw prep mati (`BB_PREP_WORKERS=0`) dan `B4S_PM4_PREP_EARLY=1`

Urutan: base → prep0 → early → base2 → prep02 (A B C A B).

| Run | fps bench (terendah) | fps interval cepat (sysstat) | GpuComm µs/draw (idle) | GpuComm ms/frame | Draw prep ms/frame | Semua thread ms/frame (antre) | Core sibuk |
|---|---|---|---|---|---|---|---|
| `pb-sr-base` | 41,0 (16,2*) | 42,6 | 12,8 (27 %) | 15,4+1,6 | 10,2+20,7 | 78,8+70,0 | 3,30 |
| `pb-sr-base2` | 40,1 (16,2*) | 42,5 | 12,7 (26 %) | 15,1+1,5 | 10,6+19,7 | 77,8+68,0 | 3,37 |
| **`pb-sr-prep0`** | **45,1 (40,3)** | **45,8** | 14,9 (14 %) | 17,9+0,6 | 0 | **69,8+46,4** | 3,17 |
| **`pb-sr-prep02`** | **45,4 (38,8)** | **45,6** | 15,1 (13 %) | 18,0+0,6 | 0 | **69,9+45,2** | 3,21 |
| `pb-sr-early` | 40,4 (27,3) | 41,3 | 12,5 (29 %) | 15,1+1,8 | 11,6+23,3 | 81,8+73,4 | 3,38 |

\* Penurunan ke 16 fps di kedua base terjadi bersamaan dengan aplikasi lain (system_server 1,16 core + kswapd; `roid.ttmd.video` 1,27 core), bukan karena draw prep (`sysstat-summary.txt` "slow"). Jadi yang dibandingkan fps interval cepat.

**Kesimpulan:**
- **Draw prep mati: +7 % fps di SR60** (42,55 → 45,7 interval cepat; 40,6 → 45,3 bench), dua kali, sama arah.
- GpuComm naik **+2,2 µs/draw** (12,75 → 15,0; +2,5 ms/frame) dan idle-nya turun 27 → 13 %. Tetapi CPU seluruh proses turun **−8,5 ms/frame (−11 %)** dan waktu antre CPU turun **−23 ms/frame (−34 %)**. Per detik: 3,33 → 3,19 core walau fps lebih tinggi. Artinya: di HP yang 4 core besarnya penuh, draw prep membakar lebih banyak CPU daripada yang dihematnya.
- `B4S_PM4_PREP_EARLY=1`: draw siap 76,7 → 89,6 %, GpuComm hanya −0,25 µs/draw, draw prep +1,4 ms/frame CPU, fps tidak naik (41,3). **Tolak.**
- Gambar: `battle.png` dari `pb-sr-prep0` dan `pb-sr-base2` saya lihat: adegan sama, pemain diam di start gate, tidak ada cacat. Overlay HUD menyala di HP ini (setelan app), sama di semua arm: prep0 "FPS 48, CPU 41 %, GPU 80 %", base2 "FPS 44, CPU 43 %, GPU 77 %". Draw prep hanya cache keadaan pipeline, jadi gambar memang tidak bergantung padanya.

### 3.2 SR batas 30 (setelan pemain biasa): beban CPU

| Run | fps (terendah) | GpuComm ms/frame (µs/draw) | Draw prep | Semua thread ms/frame (antre) | Core sibuk | Thread game, % satu core | Board |
|---|---|---|---|---|---|---|---|
| `pb-sr30-base` | 29,7 (19,8) | 17,7+2,0 (14,7) | 11,1+24,2 | 87,8+78,0 | 2,63 | 317 % | 34,4 °C |
| `pb-sr30-prep0` | 29,9 (22,2) | 22,1+1,1 (18,4) | 0 | **83,3+52,2** | **2,50** | **303 %** | 35,0 °C |

- Di batas 30 hematnya lebih kecil: **−4,5 ms CPU/frame (−5 %), −0,13 core**, antre −26 ms/frame. GpuComm per draw lebih mahal di batas 30 (14,7 → 18,4 µs/draw) dan menutup sebagian hemat (dugaan: governor menurunkan clock nyata saat ada waktu luang; clock nyata tidak terbaca tanpa root).
- fps tetap 30. Suhu board tidak bisa dibandingkan dari run 2 menit (urutan: prep0 dijalankan lebih dulu, setelah 3 run SR60).
- GpuComm masih punya ruang di batas 30 (23 ms dari 33 ms per frame).

### 3.3 Kualitas batas 60, `BB_GPU_PROFILE=2 BB_TBR_STATS=1`: draw prep mati, UBWC, HOIST

Urutan: gp → noubwc → hoist → prep0 → prep02 → gp2. HP makin hangat: big-core cap rata-rata 2.400 / 2.285 / 2.400 / 2.065 / 2.163 / 2.128 MHz, board 36,7-39,9 °C. Run prep0 terganggu `dex2oat` (0,96 core) + WhatsApp ~30 s, prep02 dan gp2 oleh system_server/Instagram/Facebook (`sysstat-summary.txt` "slow"). Karena itu yang dibandingkan adalah fps interval cepat dan ms per frame.

| Run | fps bench (terendah) | fps interval cepat | GPU sibuk ms/frame | Scene 960x540+depth: ms (begin/frame) | Warna-saja 960x540: ms (begin) | GpuComm µs/draw | Copies ms/frame | Semua thread ms/frame |
|---|---|---|---|---|---|---|---|---|
| `pb-kq-gp` | 28,0 (8,7) | 28,8 | 32,94 | 11,62 (52,8) | 9,26 (64,2) | 14,85 | 4,6 | 114,7 |
| `pb-kq-gp2` | 27,4 (19,8) | 28,2 | 32,92 | | | 15,25 | 4,75 | 121,4 |
| `pb-kq-prep0` | 24,6 (4,9)* | 28,9 | 31,74 | 10,98 (49,2) | 9,27 (70,2) | 17,94 (cap 2.065) | 4,5 | 107,4 |
| `pb-kq-prep02` | 26,6 (8,9)* | 28,9 | 31,93 | | | 17,79 (cap 2.163) | 4,5 | 106,2 |
| `pb-kq-noubwc` (`TU_DEBUG=noubwc`) | 25,9 (15,2) | 26,9 | **34,70** | 12,75 (48,8) | 9,72 (67,5) | 15,53 | 5,15 | 124,4 |
| `pb-kq-hoist` (`BB_TBR_HOIST=1`) | **19,8 (9,1)** | – | **38,06** | **16,19 (25,2)** | 8,81 (24,0) | 18,01 | **28,55** | 156,9 |

\* gangguan aplikasi lain (lihat di atas).

**Kesimpulan:**
- **Draw prep mati di Kualitas:** fps interval cepat sama atau sedikit naik (28,5 → 28,9), CPU proses **−9,5 %/frame** (118,0 → 106,8 ms) walau clock lebih rendah. Kualitas di Poco dibatasi GPU (~33 ms), jadi GpuComm yang +3 µs/draw tidak terasa. Q1 aman di preset berat juga.
- **UBWC sudah aktif** di Adreno 710: memaksanya mati menambah **+1,76 ms GPU** (+5 %) dan −2 fps. Jadi bendera `eStorage`/`eMutableFormat` di `image.cpp` tidak mematikan UBWC di sini. Perbaikan flag gambar tidak memberi apa-apa untuk A7 (hanya mungkin untuk AFBC Mali, M4).
- **`BB_TBR_HOIST=1` sendiri: −29 % fps.** Pass memang menyatu (begin scene 52,8 → 25,2; warna-saja 64,2 → 24,0; "begun again" 960x540 71,5 → 3,0/frame), tetapi HOIST menyalin **6.316 potongan vertex = 76,6 MB/frame** ke stream ring (copies 4,6 → 28,6 ms/frame) dan pass scene jadi lebih lambat (11,6 → 16,2 ms; dugaan: vertex dibaca dari memori ring yang host-visible). Kegagalan kombinasi 4 flag di dev20 (16,3 fps) sebagian besar dari HOIST. Untuk Mali perlu rancangan lain (M2).

---

## 4. Yang tidak perlu dilakukan (data sudah menolak)

| Ide | Data | Sumber |
|---|---|---|
| `TU_DEBUG=sysmem`, `BB_TBR_CLEARATT` di Adreno | 26,1 / 26,2 vs 26,5 fps; GPU 36,0 / 36,3 vs 37,0 ms | `poco-runs-2026-12-07.md` baris 77-85 |
| Gabungan HOIST+DEPTHRW+MERGE+CLEARATT | 16,3 fps, 127/131 sampel < 18, kedip | `gpu-time.md` baris 309-316 |
| Turunkan resolusi lagi untuk Adreno 7xx di batas 30 | Ringan dan SR sama-sama 30 fps; 9,3 ms geometri tidak turun dengan resolusi | `_PERFORMA_LENGKAP.md` baris 42-46; `map-effects-cost.md` baris 15-19 |
| Anisotropi < 4x | +2 %, dalam noise | `poco-runs` §8 (baris 99-106) |
| `B4S_TEX_MEM=low` di Adreno | 29,8 vs 30,0 fps, terendah lebih buruk | `poco-runs` §7 (baris 87-97) |
| Kurangi efek map/kabut demi fps | −0,6..−3 fps di start gate (tidak ada gain) | `poco-runs` §9 (baris 108-130) |
| LOD model untuk CPU | menghemat vertex, bukan draw; µs/draw tetap | `model-lod-patch.md` baris 25-28 |
| `B4S_CRIT_NICE=-10` | 26,3 vs 26,1-26,2 fps | `thread-budget.md` baris 65-67 |
| `B4S_THREAD_BUDGET=1` di Kualitas | 28,6 vs 28,4 fps (planner A, hari ini) | `20261207-pa-tb-base1`, `-pa-tb-on1` |
| Lebih dari 1 recorder thread | core besar sudah penuh (3,7/4); agy: multithread recording merugikan CPU ≤ 4 core | §1.2; riset agy §1.5 |
| nDraw `=mesh` sebagai default | PM4 + reuse (23,2k siklus/draw) sudah di bawah mesh (29-30k) | `cpu-per-draw-plan.md` baris 60-62 |
| `B4S_TLS_SLOTS=1` default | belum terbukti; dugaan layar putih di G76 | `cpu-per-draw-plan.md` baris 249-251 |
| ADPF nyala | 26,9 / 29,8 vs 29,2 / 30,0 fps | `_PERFORMA_LENGKAP.md` baris 73-76 |
| `BB_FRAMES_AHEAD=2` | 25,9-26,2 vs 26,4-26,7 fps, terendah lebih buruk | `_PERFORMA_LENGKAP.md` baris 33-37 |
| `B4S_PM4_PREP_EARLY=1` | draw siap 76,7 → 89,6 %, tetapi CPU draw prep +1,4 ms/frame, fps 41,3 vs 42,55 | §3.1 (`pb-sr-early`) |
| `BB_TBR_HOIST=1` (bentuk sekarang) | 19,8 vs 28,0 fps, GPU 38,1 vs 32,9 ms, copies 28,6 ms/frame | §3.3 (`pb-kq-hoist`) |
| Ubah flag gambar demi UBWC di Adreno 7xx | UBWC sudah aktif: `TU_DEBUG=noubwc` +1,76 ms GPU | §3.3 (`pb-kq-noubwc`) |
| Worker draw prep dikurangi ke 2 sebagai jalan tengah | 2 worker (thread budget) tidak menurunkan CPU draw prep (13,0 vs 12,4 ms/frame); yang menurunkan hanya 0 worker | `20261207-pa-tb-on1` vs `-pa-tb-base1` (planner A), §3.1 |
| Potongan CPU untuk Mali G57/Bifrost | yang membatasi `vkQueueSubmit` 40-96 ms/frame (GPU/driver) | §1.5, §1.6 |

---

## 5. Riset luar (agy, `docs/research/agy-light-2026-12-07.md`)

Run pertama (claude-opus-5-5-high) berhenti (SIGTERM) tanpa hasil; run kedua kena kuota 429; hasil dari `gemini-4-neon-xhigh`.
Yang dipakai di rencana ini:
- Mali: setiap `LOAD_OP_LOAD`/`STORE_OP_STORE` = baca/tulis tile memory ke DRAM; PanVK menjalankan preload shader per tile (Collabora, Mar 2026). `STORAGE`/`MUTABLE` mematikan AFBC (agy §2.2, belum dicek). agy juga bilang hal yang sama untuk UBWC Turnip; di Mesa aturan itu bergantung pada sifat chip (`tu_image.cc` baris 600-665), dan **di Adreno 710 terukur UBWC tetap aktif** (§3.3), jadi klaim itu tidak berlaku di sini.
- BC di Mali: `leegao/bcn_layer` (Winlator Mali) transcode BC → ASTC/ETC2 dan BC4/5 → EAC di GPU; encoder Spark ~1 ms per 1024² di HP murah (agy §2.3). Arm forum: re-kompresi ke ASTC menambah memori ~2x dibanding BC dan bisa stutter (pencarian web saya).
- Driver tanpa push descriptor: pool per frame + update template + set cache + `UNIFORM_BUFFER_DYNAMIC` (yuzu, Dolphin, RPCS3, Granite; agy §3.1).
- Gabung draw: RPCS3 PR #15483/#16466/#16479/#16870 (agy §1.2).
- Peringatan dari agy yang **tidak** dipakai: "dirty bits + key memo" dan "fast path binding" sudah ada di port ini (texture set memo 98,8 % hit, render state 94 %, memo akses; `cpu-per-draw-plan.md` baris 46-48). Bayangan setengah laju tidak dicoba karena mengubah gambar.

---

## Diskusi dengan rencana A

Dibaca: `docs/research/opt-plan-A-stutter.md`, run `build/phone-logs/20261207-pa-*` dan `-pa2-*`. Dua run baru dari saya untuk satu titik yang bisa bertentangan (pacing vsync di batas 60), di APK bersih dev43-menu (`Patches: 46 writes`, lastUpdateTime 22:45:12), lalu HP dikembalikan dan lock dilepas.

### D1. Usulan A: menambah atau menghemat CPU/GPU?

| Usulan A | Efek CPU/GPU | Data |
|---|---|---|
| Q1 bench: pisahkan interval reclaim + varian combat | nol | Metode saya sama: §3 memakai "fps interval cepat" (sysstat ≥ 25 fps). Setuju. |
| Q2 simpan cache pipeline di luar flip battle | hemat hanya saat ada ≥ 10 pipeline baru: syaratnya `num_new_pipelines >= 10 && elapsed >= 20` (`vk_pipeline_cache.cpp` baris 614) | **0 simpan** di 13 run `pb-*` saya (pemain diam); 7 di `d42-poco`, 1 di `pa-mash-kq`, 2 di `pa-tb-base1`. Tidak mengubah beban rata-rata. Hanya menghapus stall 40-87 ms (data A). Setuju, tanpa biaya. |
| Q3 `B4S_PACE_VSYNC=1` default | **nol di batas 60** (diukur hari ini) | `pb2-sr-prep0-vs` vs `pb2-sr-prep0` (sesi sama, SR60, draw prep mati): fps interval cepat **44,7 vs 43,9**, CPU proses 69,95 vs 69,8 ms/frame, flip → tampil 28,1 vs 28,4 ms. Di 45 fps pada panel 59,86 Hz frame tetap campuran 1 dan 2 refresh (`Pacing:` shown ≈160/70 per 5 s): pacing hanya bisa merapikan batas 30. Tidak ada konflik dengan potongan CPU saya. |
| Q4 peringatan "HP sibuk" | nol | — |
| Q5 thread budget bukan default | — | Setuju. Tambahan: 2 worker draw prep dari budget **tidak** menurunkan CPU draw prep (13,0 vs 12,4 ms/frame, `pa-tb-on1` vs `-base1`); yang menurunkan hanya 0 worker (Q1 saya). |
| Q6 stdout dengan buffer | sangat kecil, hanya saat statistik nyala | game.log run saya 0,8-1,7 MB per ±5 menit (13-38 baris/s). Baris `Stall:` 244-338 per run normal, 1.098 di run terganggu (`pb-kq-prep0`). Perkiraan ≤ 1 % satu core **(dugaan: ±40 write syscall/s ke FUSE)**. Pemain biasa (statistik mati) tidak kena. Prioritas rendah, tidak konflik. |
| Q7 `setGameState(isLoading)` | nol saat battle; mungkin clock naik saat loading (panas sebentar) | tidak diukur |
| Q8 ukur kernel time frame pertama | nol | — |
| L1 governor "stabil 30": resolusi → bayangan → batas fps | lihat D3: urutan yang benar tergantung bottleneck | — |
| L2 kompilasi ke worker | total CPU sama, pindah dari GpuComm | kompilasi jarang saat diam (0-2 per run), 36 di combat Kualitas (`pa-mash-kq`) |
| L3, L4 | waktu loading / memori | L4 (memori G57) bertemu L1 saya: BC → ETC2/ASTC memotong 1,7 GB Vulkan memory G57 (BC1 9x di PanVK), jadi mengurangi fault dan swap yang A temukan |

### D2. Reclaim memori (95 % detik < 18 fps): apakah nilai usulan saya berubah?

- **Angka saya sudah di luar detik reclaim.** §3 membandingkan fps interval cepat, setara "bersih" versi A. Jadi +7 % SR60 dan −9,5..−11 % CPU adalah angka detik bersih.
- **Draw prep tidak membantu dan tidak merusak di detik reclaim.** Saat ada aplikasi lain, worker SCHED_IDLE sudah kelaparan: di `pb-sr-base2` saat fps turun ke 20-23, draw siap turun ke **63-65 %** (normal 75-80 %). fps interval lambat: base SR60 16,9 / 17,0; Kualitas `pb-kq-gp` 14,9, `-gp2` 11,6 vs `pb-kq-prep0` 11,8, `-prep02` 13,7. Tidak ada beda. Jadi Q1 saya **tidak** memperbaiki dip < 18 fps. Itu tugas Q4 A (pemain menutup aplikasi).
- **A mereplikasi hasil saya sendiri di batas 30:** `pa2-kq30-prep0a`/`-b` (Kualitas, draw prep mati) fps interval cepat **29,4 / 29,5** vs base A `pa-tb-base1` 28,9 dan `-base2r` 29,0. CPU proses **100,8 / 98,8 ms/frame** vs 113,4-121,2 (−13..−17 %).
- **Rentang gain SR60 yang jujur:** tiga run draw prep mati 45,8 / 45,6 / 43,9 vs base 42,6 / 42,5 → **+3..+7,5 %**. CPU proses −11 %/frame di ketiganya.
- Yang berubah: nilai Q1 di **batas 30** adalah panas/throttle, bukan fps (Ringan/SR bersih sudah 30, kata A). A sendiri menunjuk throttle sebagai penyebab #2 (730 dev36: 74 % detik < 18 di cap 800-999 MHz). CPU −5..−17 % pasti tidak memperburuk itu, tapi efeknya ke throttle belum diukur **(dugaan)**: perlu run 10 menit.

### D3. Konflik dan siapa yang didukung data

| Konflik | A | B | Data |
|---|---|---|---|
| Kenapa Kualitas di Poco < 30 | "kurang tenaga CPU dan throttle" (§2 #2) | **GPU** yang membatasi pada clock penuh | `pb-kq-gp`: GPU sibuk 32,9 ms dari frame 34,7 ms (idle antar submission 1,7 ms). Draw prep mati menambah GpuComm +3 µs/draw dan memotong CPU 9,5 %, **fps tidak berubah** (28,5 → 28,9). `TU_DEBUG=noubwc` +1,76 ms GPU → **−2 fps**: fps mengikuti waktu GPU, bukan CPU. **Data mendukung B** di cap 2,4 GHz. Throttle A benar untuk malam dev41 (cap 1,9 GHz): di sana GpuComm ikut jadi batas. |
| Urutan governor L1 | resolusi → bayangan → batas fps | menurut bottleneck | Bila GPU yang membatasi (Kualitas Poco): resolusi dulu masuk akal, tapi ~9,3 ms geometri scene tidak ikut turun (`map-effects-cost.md` baris 15-19). Bila CPU yang membatasi (SR60, A6, 730 yang throttle): resolusi hampir tidak membantu. Bayangan mati membantu **keduanya**: −221 draw (−18 %) dan −2,4 ms GPU, SR60 38,7 → 43,7 fps (`poco-runs` baris 49-51). Usul: governor membaca idle GpuComm (`Frame stats`) dan idle GPU antar submission. Bila tidak jelas, bayangan dulu. |
| Pacing vsync di batas 60 | default nyala | khawatir memakan gain SR60 | Diukur: tidak ada biaya (D1). **Konflik hilang.** |
| Thread budget | bukan default | sama | sepakat |

### D4. Lima langkah pertama rencana gabungan (berurutan, satu A/B tiap langkah)

| # | Langkah | Dari | Satu A/B |
|---|---|---|---|
| 1 | **Draw prep mati secara default** (`BB_PREP_WORKERS=0` di launcher; env.txt menang) | B-Q1 | Sudah terbukti di Poco (`pb-sr-*`, `pb-kq-*`, `pb2-sr-*`, A: `pa2-kq30-*`). A/B sisa: **tester G615** (GpuComm idle 2,4 %, satu-satunya kelas yang bisa rugi), `BB_PREP_WORKERS=0` vs default, 10 menit tiap arm, fps interval bersih + baris `CPU per frame`. |
| 2 | **Bench membaca interval bersih + varian combat** (alat untuk semua langkah berikut) | A-Q1 | Skor ulang run hari ini; satu pasangan diam vs combat di Kualitas: fps bersih dan hitch ≥ 100 ms/menit harus muncul seperti `pa-mash-kq` (36 kompilasi). |
| 3 | **Cache pipeline tidak disimpan di flip battle** | A-Q2 | Varian combat Kualitas, `B4S_CACHE_SAVE=flip` vs `loading`: jumlah Stall ≥ 40 ms tepat sesudah simpan; fps bersih tidak turun. |
| 4 | **Penempatan thread di HP 2 core cepat + klaster lain yang cepat** (8 Elite) | B-Q2 | Tester 830, batas 60: `B4S_BIG_THREADS=none` vs default; core proses berjalan (sekarang 1,6-1,8), antre JobThread (sekarang 20 %), fps (sekarang 28-35). |
| 5 | **`B4S_PACE_VSYNC=1` default** | A-Q3 | Batas 60 di Poco sudah netral (D1). A/B sisa: **tester 120 Hz (830/730)** di batas 30, `B4S_PACE_VSYNC=0` vs 1 dengan `SFLAT=1`/rekaman layar: frame 5 refresh per detik 1,4 → 0. |

Sesudah itu: governor menurut bottleneck (A-L1 + D3), SRT pure + spin 0 (B-Q3/Q4, satu sesi Poco), profil GPU Mali (B-Q5), lalu kompilasi async (A-L2) dan BC transcode untuk Mali (B-L1, sekaligus A-L4).

### D5. Run tambahan (Poco X6, dev43-menu bersih)

| Run | Env | fps bench (terendah) | fps interval cepat | GpuComm µs/draw (idle) | Semua thread ms/frame | `Pacing:` shown 1/2 refresh per 5 s | cap / board |
|---|---|---|---|---|---|---|---|
| `pb2-sr-prep0-vs` | SR60, `BB_PREP_WORKERS=0`, `B4S_PACE_VSYNC=1` | 44,1 (25,6) | 44,7 | 14,96 (13,9 %) | 69,95+47,2 | 155-162 / 69-73 | 2.400 / 38,1 °C |
| `pb2-sr-prep0` | SR60, `BB_PREP_WORKERS=0` | 43,0 (13,5) | 43,9 | 14,71 (19,8 %) | 69,8+58,2 | (pacing mati) | 2.400 / 37,4 °C |
