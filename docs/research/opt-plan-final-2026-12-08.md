# Rencana optimasi gabungan: lebih ringan dan lebih sedikit stutter (8 Desember 2026)

Hasil diskusi dua perencana. Rencana lengkap dengan semua angka dan sumbernya:
- [opt-plan-A-stutter.md](opt-plan-A-stutter.md): stutter dan pacing frame; kritiknya atas rencana B ada di bagian
  "Diskusi dengan rencana B".
- [opt-plan-B-ringan.md](opt-plan-B-ringan.md): beban CPU dan GPU; kritiknya atas rencana A ada di bagian
  "Diskusi dengan rencana A".
- Riset luar lewat agy: [agy-stutter-2026-12-07.md](agy-stutter-2026-12-07.md) dan
  [agy-light-2026-12-07.md](agy-light-2026-12-07.md). Model Opus kena kuota; Gemini 4 Neon yang berhasil.
- Semua uji HP dijalankan di Poco X6 dengan APK bersih 0.1.3-dev43-menu: label `20261207-pa-*`, `pa2-*`, `pb-*`,
  `pb2-*` di `build/phone-logs`. Run yang tidak sengaja memakai APK uji profiler sudah dibuang dan diulang.

## Yang disepakati kedua perencana

1. **Detik patah-patah di Poco hampir semuanya datang dari luar game.** 69 dari 73 interval di bawah 18 fps
   (95 %) terjadi saat kernel sedang membersihkan memori, yaitu saat Android menutup atau memulai aplikasi lain.
   Di luar detik-detik itu:
   - Ringan dan Super Ringan stabil 30 fps (p10 = 30);
   - Kualitas p10 23,5–28,2.
2. **Mematikan draw prep (`BB_PREP_WORKERS=0`) adalah penghematan CPU terbesar yang sudah terbukti.**
   - Super Ringan batas 60: +3 sampai +7,5 % fps, dengan CPU proses −11 %.
   - Kualitas batas 30: fps 28,9 → 29,4, dengan CPU −13..−17 %.
   - Stutter tidak memburuk. Di Super Ringan frame patah justru turun dari 14,1 ke 6,6 per menit.
3. **Hitch kedua adalah kompilasi shader/pipeline saat battle.** Ini terjadi pada 9–11 % jendela battle di HP
   tester (31 % di S10+), dengan frame terburuk 86–102 ms. Bench Poco yang diam menyembunyikannya; dengan combat
   lewat file pad, Kualitas mencatat 36 kompilasi.
4. **Menyimpan cache pipeline di flip battle menyebabkan frame 40–87 ms.** Pemanggilnya `SavePipelineCache` di
   `liverpool.cpp:636`. Penyimpanan cukup dipindah ke saat loading atau menu dijeda.
5. **Penyebab Kualitas di bawah 30 di Poco bergantung pada keadaan HP.** Saat clock penuh, GPU yang membatasi
   (32,9 ms). Saat HP panas dengan cap 1,9 GHz, CPU yang membatasi. Keduanya sama-sama dekat batas 33,3 ms.
6. **Saat CPU yang membatasi, menurunkan resolusi hampir tidak membantu di Adreno.** Geometri 9,3 ms tidak turun
   dengan resolusi. Urutan penurun kualitas otomatis menjadi: bayangan → pantulan air → resolusi → batas fps.

## Lima langkah pertama (berurutan, satu A/B tiap langkah)

| # | Langkah | Asal | A/B yang masih perlu |
|---|---|---|---|
| 1 | **Alat ukur**: ringkasan bench dengan fps/p10 "bersih" (tanpa detik reclaim), hitch ≥ 100 ms per menit, kill/start aplikasi lain, frame > 1,5× median, dan varian combat lewat file pad | A-Q1 | Hitung ulang run 7 Desember. Dua run base harus berselisih p10 bersih ≤ 1 fps |
| 2 | **Draw prep mati secara default** (`BB_PREP_WORKERS=0` di launcher; env.txt tetap menang). Ringan dan Super Ringan sekarang; Kualitas/Seimbang setelah A/B dalam keadaan panas | B-Q1 | Kualitas batas 30, board ≥ 40 °C dan cap ≤ 1,9 GHz, base vs prep0. Kalau p10 bersih turun > 1 fps, Kualitas tetap memakai worker. Tester G615 lewat env.txt |
| 3 | **Cache pipeline tidak disimpan di flip battle**, tapi saat loading atau menu dijeda | A-Q2 | Varian combat Kualitas, `flip` vs `loading`: jumlah stall ≥ 40 ms tepat sesudah simpan |
| 4 | **Penempatan thread di HP dengan 2 core prime lambat (8 Elite)**: thread game tidak lagi terkunci di 2 core yang clock-nya hanya 1,0–1,7 GHz | B-Q2 | Tester Xiaomi 15, batas 60, `B4S_BIG_THREADS=none` vs default: core berjalan (sekarang 1,6–1,8), fps (sekarang 28–35) |
| 5 | **`B4S_PACE_VSYNC=1` secara default** (di batas 60 sudah terbukti netral) | A-Q3 | Tester 120 Hz (8 Gen 1, 8 Elite) di batas 30, 0 vs 1, rekaman layar: judder 1 dari 22 frame → 0 |

Setelah lima langkah itu: detektor "HP sibuk" (A-Q4; peringatan memori yang sekarang tidak pernah muncul), hitch
kompilasi (A-L2), penurun kualitas otomatis dengan urutan baru (A-L1), recorder per draw yang lebih murah (B-M1).

## Untuk Mali (besar)

- Profil GPU pertama dari tester Mali (`BB_GPU_PROFILE=2`).
- Mali G99: `vkQueueSubmit` 40–54 ms per frame.
- Tekstur BC → ASTC/ETC2 di texture cache: di PanVK, BC1 sekarang 9× lebih besar. Transcode dikerjakan saat loading,
  bukan saat battle.
- Jalur driver bawaan Mali (`stock-vulkan-drivers.md`).
- Memori Mali/8 GB (A-L4): fault proses sampai 10.722/s, swap 6,4 dari 7,7 GB di G57.

## Yang tidak dilakukan (ditolak oleh data hari ini)

| Ide | Alasan |
|---|---|
| `B4S_THREAD_BUDGET=1` | dua pasangan uji berlawanan arah; 2 worker tidak menurunkan CPU |
| `BB_IMAGE_REUSE_MB=384` | 0 % image memakai memori parkir |
| `B4S_PM4_PREP_EARLY=1` | draw siap 77 → 90 %, fps tidak naik, CPU naik |
| `BB_TBR_HOIST=1` | 28,0 → 19,8 fps (menyalin 76,6 MB vertex per frame) |
| UBWC dimatikan / flag gambar diubah | UBWC sudah aktif; mematikannya −2 fps |
| CRIT_NICE/HEADROOM, ADPF di Poco, `BB_FRAMES_AHEAD=2`, latensi rendah dimatikan, TU sysmem, CLEARATT, pin afinitas, madvise di Poco | lihat bagian "Jangan dilakukan" di kedua rencana |
| Resolusi lebih rendah di Adreno 7xx, anisotropi, TEX_MEM low di Adreno, efek map, LOD untuk CPU | tidak mengubah waktu CPU per frame |
| Menyertakan cache shader jadi di APK | aturan shader-offline.md |

## Catatan

- Precision shader (B-Q6) membuat semua pipeline dikompilasi ulang pada sesi pertama. Kalau dipakai, harus dengan
  pemberitahuan, dan cek rambut Hanbei.
- Klaim agy yang belum dicek di HP: dukungan GPL (graphics pipeline library) di Turnip/PanVK, dan nomor MR Mesa
  !44838.
