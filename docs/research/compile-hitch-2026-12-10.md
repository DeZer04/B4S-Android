# Hitch kompilasi: draw kecil ber-depth async (Q3) dan resep shader dari cache pemain (M2-1 tahap 1) (10 Desember 2026)

Dasar: [optimize-plan-2026-12-09.md](optimize-plan-2026-12-09.md) §1 (#3), §2.5, §3 butir **Q3** dan **M2-1**, §5.
Branch `opt-q3` dari `acb5bb5`. **Belum diuji di HP.** Semua perilaku baru ada di balik env.txt dan mati secara default.

Tanda: **[U]** = diukur (log atau tes host disebut), **[P]** = perkiraan.

## 1. Ringkasan

| Butir | Switch (env.txt) | Default | Isi |
|---|---|---|---|
| Q3 | `B4S_ASYNC_SMALL=depth` | mati | draw ≤ 12 indeks yang merupakan efek di dunia 3D ikut async; pass layar penuh tetap sinkron |
| M2-1 tahap 1 | `B4S_SHADER_PREPARE=1` | mati | resep dari cache pemain dipakai saat start (`PrebuildFromRecipe`) dan diperbarui di latar saat game jalan |
| Komentar usang | - | - | `vk_pipeline_cache.cpp`: `BB_ASYNC_PIPELINES` nyala secara default (`bbport_settings.cpp` Load), bukan opt-in. Baris log `GPU: new pipelines ... compile on N threads (...)` ikut diperbaiki |
| Alat ukur | - | - | tidak diubah: `bench_clean.py` versi Q1 (`72276fc` di `static-recomp`) sudah menghitung hitch kompilasi per menit battle dan di 60 s pertama |

## 2. Q3: draw kecil ber-depth ikut async

**Apa** (`vk_pipeline_cache.cpp`, `AsyncSmallDepth` + `SmallSceneEffect` dipakai di `AsyncSkippable`):
- Aturan lama "≤ 12 indeks → sinkron" mendapat pengecualian bila `B4S_ASYNC_SMALL=depth` dan draw itu:
  1. depth test nyala dengan depth buffer terpasang, fungsi pembanding bukan *always*/*never*;
  2. stencil mati;
  3. blend nyala di target 0 **atau** depth write nyala;
  4. lebih dari 4 indeks;
  5. bukan RectList.
- Aturan lain tetap berlaku: bukan frame loading (< 300 draw), bukan indirect, target harus digambar 8 frame berturut-turut.

**Kenapa tidak meninggalkan lubang** (risiko di §3 Q3: pass layar penuh ber-depth hilang 1-3 frame; layar abu-abu):
- Pass layar penuh game ini adalah satu quad 4 indeks. Dari 583 pipeline sinkron kecil **tanpa** depth test, 548 (94 %)
  memakai 4 indeks [U]. Kabut atau langit yang kebetulan ber-depth juga quad, jadi aturan 4 tetap membuatnya sinkron.
- Layar abu-abu muncul bila pass yang **menimpa** warna di belakangnya hilang. Draw ber-depth tanpa blend dan tanpa depth
  write (bentuk langit atau pencahayaan) tetap sinkron (aturan 3). Di log tester jenis ini hanya 1 pipeline [U].
- Stencil mati (aturan 2): draw yang menulis stencil adalah masker untuk pass berikutnya; tanpa draw itu, pass berikutnya
  salah area.
- Yang dibiarkan async adalah efek yang dicampur (partikel, jejak senjata) atau geometri kecil yang menulis depth. Tanpa
  draw itu selama 1-3 frame, yang tampak adalah adegan di belakangnya, sama seperti geometri besar yang sudah async.
- Fungsi depth, stencil dan jenis primitif tidak tercatat di baris log, jadi aturan 1, 2 dan 5 belum dicek dengan data [P].

**Data** (453 game.log unik di `F:\log sumeragi\tester`, baris `GPU: pipeline created on the GPU thread ... (12 indices
or fewer)`, 60 pertama per sesi) [U]:

| Jenis (≤ 12 indeks, sinkron) | Pipeline | Waktu | Q3 |
|---|---|---|---|
| depth 1, write 0, blend 1 | 695 | 8.539 ms | ikut, kecuali ≤ 4 indeks (16 pipeline, 345 ms) |
| depth 1, write 1, blend 0 | 128 | 6.035 ms | ikut, kecuali ≤ 4 indeks (55 pipeline, 1.591 ms) |
| depth 1, write 1, blend 1 | 116 | 1.793 ms | ikut, kecuali ≤ 4 indeks (81 pipeline, 537 ms) |
| depth 1, write 0, blend 0 | 1 | 0 ms | tetap sinkron |
| depth 0 (pass layar penuh) | 583 | 2.975 ms | tetap sinkron |
| **Total** | 1.523 | 19.342 ms | **± 13,9 s (72 %) bisa async** |

- Jumlah indeks yang paling sering ikut: 5 (544 pipeline, 6,4 s), lalu 7, 9, 10, 11.
- Di Poco dengan cache baru porsinya lebih kecil: per run hanya 8 pipeline ber-depth (101-114 ms) dari ± 60 (§2.5). Efek
  Q3 di Poco kemungkinan kecil; kelas lain (Adreno 6xx/8xx, Mali) lebih besar [P].

**Baris log:**
- sekali, pada draw kecil pertama yang dicek: `GPU: small depth-tested effects go without their pipeline while it
  compiles, like other geometry (B4S_ASYNC_SMALL=depth); full-screen passes still wait for theirs`;
- tiap 5 s: `GPU: draws dropped: ..., N small depth-tested effects while their pipeline compiles (B4S_ASYNC_SMALL)`.
  Baris ini sekarang juga dicetak bila hanya hitungan itu yang bukan 0;
- tiap 5 s: `GPU: compiles on the GPU thread: ... (X loading, Y with 12 indices or fewer, ...)`. Y harus turun di arm B;
- `clean-summary.txt` (`bench_clean.py` versi Q1, `72276fc`): `compile hitches (>= 50 ms, compile cause) X/min, N of M
  in the first 60 battle s`. Hitch kompilasi = `Stall:` ≥ 50 ms yang baris `compiles on the GPU thread: translations
  ...`-nya berjumlah ≥ 10 ms (definisi §2.1 rencana);
- draw kecil yang hilang, jumlah di seluruh log (dibagi menit battle dari `clean-summary.txt`):
  `grep -o '[0-9]* small depth-tested effects' game.log | awk '{s += $1} END {print s}'`.

## 3. M2-1 tahap 1: resep dari cache pemain

**Alur dengan `B4S_SHADER_PREPARE=1`:**
1. **Saat start** (`GameActivity.prepareEnvironment`, sebelum libmain dimuat; `ShaderPrepare.applyEnv`):
   - bila `files/shaders/recipe.zip` dan `gcn_shaders.bin` ada: `BB_SHADER_RECIPE`, `BB_GCN_SHADERS` dan
     `BB_WARMUP_THREADS=4` diisi. Baris env.txt datang belakangan dan tetap menang (mis. `BB_WARMUP_THREADS=1`);
   - `PrebuildFromRecipe` (sudah ada) lalu mengisi cache yang baru sekali saat start: sesudah update, ganti driver, ganti
     suffix, atau folder tes baru. Cache yang sudah berisi tidak diterjemahkan ulang (`already in cache`);
   - bila start sebelumnya mati atau ditutup saat memuat cache (penanda `warmup.inprogress` dari
     `bbport_cache_guard.h`, di folder renderer start ini), resep disisihkan dulu menjadi `recipe.zip.bad`. Alasannya:
     guard menyisihkan folder cache, termasuk `recipe.attempt`. Tanpa langkah ini, resep yang membuat driver crash akan
     dibangun ulang di setiap start.
2. **Saat game jalan** (`onCreate`, setelah libmain dimuat; `ShaderPrepare.start`), satu thread latar `b4s:ShaderPrep`,
   sekali per proses:
   - menunggu `nativeCacheReady()` paling lama 180 s. Flag baru `bbgpu_shader_cache_ready` (`vk_pipeline_cache.cpp`)
     nyala setelah warm-up, resep dan cache driver selesai. Sebelum itu folder cache bisa dihapus WarmUp atau
     disisihkan guard;
   - lalu `nativePrepare` (`shader_prepare.c`):
     - sumbernya folder cache driver yang sedang dipakai: `files/gpu` atau `files/gpu-system`, subfolder
       `cache/<serial>[suffix]` yang terakhir ditulis;
     - `BB_GPU_USER_DIR` dari env.txt **tidak** dibaca, supaya folder tes yang masih kosong tidak menimpa resep;
     - isinya zip `*.meta`/`*.key`, daftar program, lalu kode GCN program itu dari `.arc` game (lewat pkgfs bila game
       dibaca dari .pkg), semuanya ke `files/shaders/`;
   - prioritas latar (nice 10), 1 thread scan, batas 240 s untuk pack (lewat batas itu pack lama tidak disentuh);
   - semua error hanya masuk game.log. Hasilnya dipakai di start **berikutnya**.
3. "Hapus cache shader" (Reset & Bersihkan) sekarang juga menghapus `files/shaders`.

**Perubahan native:**
- `shader_prepare.c/.h`:
  - flag `B4S_SHADER_PREPARE_ONE_THREAD` dan `B4S_SHADER_PREPARE_BUDGET(s)` (bit 16-31);
  - resep tidak menyusut: bila cache sekarang punya lebih sedikit file daripada zip (cache dihapus lalu baru sebagian
    dibangun ulang), zip dan `recipe.programs` tetap;
  - pack tidak dibangun ulang hanya karena beberapa program baru. Pack lama tetap dipakai sampai 1/16 program (minimal
    32) belum ada di dalamnya. Pack baru berarti membaca dan inflate semua 100 paket (1,9 GB setelah inflate);
  - thread scan tidak mengisi disk cache pkgfs ("Cache data game"), supaya blok yang dibaca game tidak terdorong keluar;
  - JNI baru `ShaderPrepare.nativeCacheReady`; CLI host mendapat opsi `one` dan `budget=<s>`.
- `pkgfs.c/.h`: `b4s_pkgfs_thread_no_store(on)`, flag per thread untuk `dc_store`.
- `vk_pipeline_cache.cpp`: `bbgpu_shader_cache_ready()` dinyalakan setelah `BbCacheGuard::End`.

**Tes host** (rn4qsla, `clang -O2 -Wall -Wextra -DB4S_NO_PKGFS -DB4S_SHADER_PREPARE_MAIN`, 0 peringatan; 100 paket game
dan cache tiruan `~/ag/recomp/lift/shader/preptest`, opsi `one`) [U]:

| Langkah | Hasil |
|---|---|
| pertama | recipe 3.142 file, 2.503 program; pack 2.503 program (4,8 MB), 1.889 MB inflate, 7,0 s di 1 thread |
| kedua | `pack current` |
| +5 program | `pack kept (100 packages; 5 of 2508 programs not in it yet)` |
| +400 program | pack baru 2.903 program (6,0 MB), 6,2 s |
| cache dihapus, 10 meta dibangun ulang | `recipe: 3142 files kept (the cache holds fewer now)`, `recipe.programs` tidak berubah |
| `force budget=1` | `pack left as it was: past its budget of 1 s after 14 of 100 packages`, file lama utuh |
| sesudahnya | `pack current` |

Di HP, 1 thread latar di core kecil kira-kira 5-8× lebih lambat dari host: ± 35-60 s dari folder, lebih lama lewat pkgfs
[P].

**Kenapa tidak di "Siapkan game" atau sebelum ganti driver (seperti tertulis di rencana):**
- Launcher berjalan di proses lain yang tidak memuat libmain.
- Memuat libmain di proses itu belum dicek aman. Contohnya, static initializer renderer membuat folder `user` dari cwd
  bila `BB_GPU_USER_DIR` belum diset ([shader-offline.md](shader-offline.md)).
- Penggantinya: resep diperbarui setiap sesi dari cache driver yang sedang dipakai. Saat pemain update atau ganti driver,
  resep dari sesi terakhir sudah ada.

**Baris log:**
- `B4S UI: Shaders: B4S_SHADER_PREPARE=1: recipe in force (X MB, GCN pack Y MB; BB_WARMUP_THREADS=4); refreshed from
  .../files/gpu/cache/CUSA01159 once the shader cache is loaded`. Bisa juga `no recipe yet` atau
  `recipe set aside (...)`;
- dari renderer (sudah ada):
  - `Shaders: preparing N shaders of the recipe for this GPU (once)`;
  - `warm-up: N recipe shaders translated in X ms on T threads`;
  - `Shaders: recipe prepared in X s: ...`;
  - `warm-up: N pipelines in X ms on 4 threads (recipe; ...)`;
- `B4S UI: Shaders: prepare in X s (after Y s waiting for the cache): recipe: ...; pack: ...`. Bisa juga
  `pack current`, `pack kept (...)`, `recipe: N files kept (...)` atau `error: ...`.

## 4. Build

- **Sumber:** libmain dibangun di rn4qsla `~/ag/optq3`. Dasarnya `~/ag/fpslock/src`; `runtime/`-nya dicek dengan
  `diff -rq` sama persis dengan `git archive acb5bb5 runtime` (1.728 file). Setelah itu `runtime/` diganti pohon worktree
  ini.
- **Build:** NDK r28c, baris cmake combo (Release, `android-30`, `c++_static`, ccache), `ninja b4s_main -j 12`, di bawah
  `b4s-ps4.buildlock`.
- **Hasil:**
  - build penuh pertama: 617/617 langkah, 280 peringatan, 0 baris yang tidak ada di build `~/ag/fpslock`;
  - build akhir dari pohon commit `9bae679`: 9 langkah inkremental (file yang berubah dan yang meng-include `pkgfs.h`),
    1 peringatan lama (`runtime_file.c`: `_GNU_SOURCE` redefined). Isi `runtime/` yang dibangun dicek sama byte demi
    byte dengan worktree;
  - stripped `libmain.so` 21.186.496 byte, SHA-256
    `4aad83c7fe77f7d5add927550de42ee79672db775b7cd611c3e7702ecda0cb53`;
  - ekspor (llvm-nm): `Java_io_github_dezer04_b4s_ShaderPrepare_nativePrepare`, `..._nativeCacheReady`,
    `bbgpu_shader_cache_ready`;
  - ada di rn4qsla `~/ag/optq3/out/libmain-optq3.so` dan di worktree `build/optq3/libmain.so` (tidak masuk git).
- **Commit:** `daf3a4a` (komentar usang), `a4855ef` (Q3), `9bae679` (M2-1 tahap 1).
- **Java:** `javac` (jbr 17, `android-35.jar`, BuildConfig tiruan) untuk `ShaderPrepare`, `GameActivity` dan `ResetClean`:
  0 error di file itu. Error lain hanya `R` dan kelas SDL yang dibuat gradle. APK belum dibangun.

## 5. Uji di HP

Persiapan sama dengan §5 rencana: APK yang sama untuk semua arm (hanya libmain dan Java dari branch ini), mode pesawat +
Jangan ganggu, `COOL=40 SYSSTAT=1 MASH=1`, 150 s battle, urutan A B A B. `battle_bench.sh` menulis argumen KEY=VALUE ke
env.txt. Jalankan dari checkout `static-recomp` yang sudah punya `bench_clean.py` Q1 (`72276fc`).

**Q3** (Poco X6, Kualitas, folder cache baru tiap run):

```sh
COOL=40 SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261210-q3-a1 150 B4S_PRESET=kualitas \
  BB_GPU_USER_DIR=/data/user/0/io.github.dezer04.b4s/files/gpu-test-q3-a1 \
  MESA_SHADER_CACHE_DIR=/data/user/0/io.github.dezer04.b4s/cache/mesa-test-q3-a1
COOL=40 SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261210-q3-b1 150 B4S_PRESET=kualitas \
  BB_GPU_USER_DIR=/data/user/0/io.github.dezer04.b4s/files/gpu-test-q3-b1 \
  MESA_SHADER_CACHE_DIR=/data/user/0/io.github.dezer04.b4s/cache/mesa-test-q3-b1 B4S_ASYNC_SMALL=depth
# lalu q3-a2 dan q3-b2 dengan folder -a2 / -b2
```

- Satu run tambahan dengan env.txt arm B (folder baru `-b3`): event cerita dan serangan Basara, screenshot di saat efek
  pertama kali muncul.
- **Baca:**
  - `clean-summary.txt`: `compile hitches (>= 50 ms, compile cause)` per menit dan di 60 s pertama, `hitches >= 100 ms`;
  - jumlah `small depth-tested effects` (perintah grep di §2), per menit battle;
  - game.log: `GPU: draws dropped: ... small depth-tested effects`, `GPU: compiles on the GPU thread: ... with 12 indices
    or fewer`, `GPU macet`, `device lost`;
  - `battle.png` dan screenshot event.
- **Lulus** (§3 Q3):
  - hitch kompilasi ≥ 50 ms per menit turun ≥ 30 %;
  - tidak ada frame abu-abu atau hitam;
  - draw kecil yang hilang (`small depth-tested effects`) ≤ ± 200 per menit.

**M2-1** (Poco X6 lalu X7 Pro, 2+2 run):
1. **Priming, sekali per HP:** satu start biasa dengan env.txt `B4S_SHADER_PREPARE=1`, tanpa `BB_GPU_USER_DIR`, supaya
   resep dibuat dari cache pemain. Biarkan game jalan sampai game.log punya `B4S UI: Shaders: prepare in ...` dengan
   `pack: N programs` atau `pack current`. Run bench mana pun cukup (`... battle_bench.sh 20261210-m21-prime 150
   B4S_PRESET=kualitas B4S_SHADER_PREPARE=1`); run itu sendiri tidak dihitung.
2. **Arm** (folder cache baru tiap run):

```sh
COOL=40 SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261210-m21-a1 150 B4S_PRESET=kualitas \
  BB_GPU_USER_DIR=/data/user/0/io.github.dezer04.b4s/files/gpu-test-m21-a1 \
  MESA_SHADER_CACHE_DIR=/data/user/0/io.github.dezer04.b4s/cache/mesa-test-m21-a1
COOL=40 SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261210-m21-b1 150 B4S_PRESET=kualitas \
  BB_GPU_USER_DIR=/data/user/0/io.github.dezer04.b4s/files/gpu-test-m21-b1 \
  MESA_SHADER_CACHE_DIR=/data/user/0/io.github.dezer04.b4s/cache/mesa-test-m21-b1 B4S_SHADER_PREPARE=1
# lalu m21-a2, m21-b2; X7 Pro: SERIAL=JRTOTCPF5THQW865, B4S_PRESET=seimbang B4S_SHADOWS=1, label 20261210-x7-m21-*
```

- **Baca:**
  - arm B: `recipe in force`, `Shaders: preparing N shaders`, `Shaders: recipe prepared in X s` (X = tambahan waktu
    start), `warm-up: ... on 4 threads (recipe; ...)`;
  - kedua arm: `compile hitches (>= 50 ms, compile cause)` di `clean-summary.txt` (per menit battle; 150 s pertama).
- **Lulus** (§3 M2-1):
  - arm B ≤ 1,5 hitch kompilasi per menit;
  - `Shaders: recipe prepared` ada di log;
  - start ≤ +10 s.
- Bila arm B macet atau crash saat start, ulang sekali dengan `B4S_SHADER_PREPARE=1 BB_WARMUP_THREADS=1` untuk
  memisahkan resep dari warm-up paralel.

**Sesudahnya:** hapus folder tes `files/gpu-test-*` dan `cache/mesa-test-*`, kembalikan env.txt.

## 6. Yang belum (untuk nanti)

- **Default nyala** untuk kedua switch: setelah A/B di atas.
- **M2-1, sisa dari rencana:**
  - pemanggilan dari langkah "Siapkan game" dan sebelum ganti driver di proses launcher. Perlu dicek dulu apakah libmain
    aman dimuat di proses itu, atau dibuat proses `:prep` sendiri;
  - resep dari folder lain: driver lain (`gpu` ↔ `gpu-system`), suffix lain, resep impor (PC release). Zip digabung per
    nama file;
  - `BB_WARMUP_THREADS=4` sebagai default terpisah (sekarang hanya ikut bila resep dipakai), setelah diukur sendiri;
  - pack incremental: indeks program → paket saat scan pertama, supaya program baru hanya membaca paket yang
    memuatnya;
  - bila pack berkali-kali lewat batas 240 s (HP lambat, game dari .pkg), tunda percobaan berikutnya. Sekarang dicoba
    lagi di setiap sesi.
- **Alat ukur:** hitungan `small depth-tested effects` per menit battle di `bench_clean.py` Q1 (sekarang lewat grep).
- **Q3:** catat fungsi depth, stencil dan jenis primitif di baris `pipeline created on the GPU thread`, supaya aturan
  1, 2 dan 5 bisa dicek dengan log tester.
- **M2-2** (`B4S_ASYNC_TRANSLATE=1`) tidak disentuh. Dengan Q3 nyala, draw kecil ber-depth juga bisa diterjemahkan di
  latar bila switch itu dinyalakan.
