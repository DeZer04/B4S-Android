# Layar putih B4S Lite dengan folder dedup (tahap 2), 2026-12-09

Lanjutan `lite-edition-2026-12-09.md` C8. Folder `CUSA01159-lite2` (9,36 GB; 5.352 file dari
`b4s-dedup/`, 2.387 file biasa) di POCO X6, app 1.1.0-lite (112), TurnipZ v0.5.0, Ringan 860x480.

"Terverifikasi" = dibaca di kode, log HP atau data. "Dugaan" = belum dibuktikan.

## Ringkasan

- **Akar masalah belum terbukti.** Dari kode, jalur baca dedup memberi byte yang sama dan semantik yang sama dengan
  file biasa (open, fstat, read, pread, lseek, getdents). Uji PC lama (C8) dan uji baru di bawah lulus. Tidak ada
  pembaca path host yang membaca file yang ada di index.
- **Fakta baru dari HP:** `B4S_DEDUP=auto` → layar putih; `B4S_DEDUP=shared` → layar hitam. Selain itu kedua sesi
  sama. Dua mode itu hanya berbeda di **waktu** (auto membuka pack sendiri per file saat baca pertama, di FUSE
  `/sdcard`). Datanya sama. Jadi dugaan terkuat sekarang: **race yang bergantung waktu**, bukan byte yang salah. Tapi
  ini belum terbukti.
- **Dibangun: diagnostik** (semua mati bawaan): `B4S_DEDUP_LOG`, `B4S_DEDUP_VERIFY`, `B4S_DEDUP_DELAY_US`. Satu sesi HP
  dengan baris env di akhir dokumen menjawab: byte yang diterima game benar atau tidak, file apa yang dibuka game
  sebelum macet, ada baca yang tidak pernah selesai atau tidak, folder hilang atau tidak.
- **Tidak ada perubahan perilaku** tanpa switch, kecuali satu baris peringatan bila pembaca path host meminta file index
  (tidak pernah terjadi sekarang).
- **Masalah terpisah (stage 1, bukan dedup):** sesudah film `evp` yang dibuang (`evp038_20`, `evp015_20`), game tidak
  pernah memanggil `sceAvPlayerAddSource`, dan panggung tidak dimuat. Lihat bagian 5.

## 1. Sesi HP (terverifikasi dari log)

| Log | Folder | Mode | Cache pipeline saat start | Layar | Alur |
|---|---|---|---|---|---|
| `20261209-lite-poco-user/game.log` (= `game-prev.log` di user2/3/4) | lengkap `B4S/CUSA01159` | - | 16 pipeline | normal | op_01 → fr-bg_00 → persiapan battle → st012 |
| `user2/game.log` | lite2 | auto | 671 | putih (`white.png`, 255/255/255) | op_01 → fr-bg_00 → cs-bg_00 → evp038_20 (hilang) |
| `user3/game.log` (= `user4/game.log`) | lite2 | auto | 671 | putih | sama, 7 menit, tidak ada panggung |
| `user5/game.log` | lite2 | shared | 672 | **hitam** | op_01 → cs-bg_00 → evp015_20 (hilang), 1,4 menit |

- Semua sesi lite2: 30 fps, input jalan, 0 `not found`, baris init dedup benar, tidak ada error baca dedup.
- Baris ringkasan dedup saat keluar tidak pernah muncul. `runtime_file_report` tidak dipanggil di Android, karena game
  berakhir lewat SDL quit / `killProcess`. Karena itu diagnostik baru mencetak ringkasan tiap 10 s.
- "Tidak ada baris pipeline compiled" di sesi putih **bukan** tanda masalah. Sesi baik sebelumnya menyimpan cache
  7.155.061 byte (671 pipeline) di app yang sama, dan sesi lite2 memuat semuanya saat start (6,4 s). Menu tidak butuh
  pipeline baru. Baris `Guest image … has no usable Vulkan format` ada di kedua sesi.
- **Faktor pengganggu** (bukan dedup, belum dipisahkan): semua sesi lite2 adalah sesi pertama dengan cache pipeline
  hangat 671 pipeline, dan dengan save yang ditulis sesi baik (`BSR4_SUMERAGI.DAT`). Sesi folder lengkap dengan keadaan
  yang sama belum ada. Lihat run C di bagian 7.

## 2. Apa yang dibaca menu (terverifikasi dari `index.b4sd` dan `b4s-lite.json`)

- File yang di-dedup per folder: `rom/st` 3.156, `rom/pl` 1.198, `rom/ui` 328, `rom/em` 291, `rom/demo` 276,
  `sound/bgm` 43, `sound/voice_pick` 36, `sound/event` 19, `rom/coin` 2, `rom/ho` 2, dan `rom/game_common.arc`.
  Totalnya 5.254 `.arc` + 98 `.sspr`.
- **Menu memakai file index:**
  - `rom/game_common.arc` (19,8 MB, 22 segmen): font `BSR4Font`, panel sistem;
  - `rom/ui/title.arc` (60,2 MB, 382 segmen): termasuk `ui\scene\scene_tex` (`menu-resolution.md`);
  - `rom/ui/init.arc`, `game.arc`, `config.arc`, `pause.arc`, `charSelTex.arc`, `battle_prepare.arc`;
  - 207 file `rom/ui/tex/jpn/...`.
- **Tetap file biasa:** `sa/PS4` (shader), `BasaraShader/BasaraShaderPackage.mfx`, `system/` (termasuk
  `system/texture/NullWhite.tex`, tekstur putih bawaan MT Framework), `movie/`, `rom/ui/aTitle.arc` (112 byte),
  `cs.bin`, `ps4.chunk`, `swap_path.sap`.
- **Dugaan:** layar putih penuh (255,255,255) cocok dengan tekstur yang gagal dimuat atau belum dimuat lalu diganti
  `NullWhite`. Hitam cocok dengan target yang tidak pernah digambar. Keduanya cocok dengan resource UI dari file index
  yang tidak sampai ke GPU.

## 3. Yang dicek dari kode: PC vs HP, auto vs shared

**Jalur baca** (`b4s/dedupfs.c` `read_segments`, `pcport/runtime_file.c` `dedup_read`):

- Hanya `pread` per segmen. Tidak ada posisi file, `lseek` atau `read()` pada descriptor pack. Posisi untuk
  `read()`/`lseek` game ada di `File.dd_pos` per descriptor game, sama di kedua mode.
- Offset pack < 2^30 (pack terbesar 1.073.730.849 byte). Jadi tidak ada masalah offset 2^31/2^32. `off_t` 64-bit di
  arm64 bionic.
- `EINTR` diulang. Baca pendek dari kernel (mis. halaman diproteksi di tengah) dilanjutkan. `EFAULT` kembali ke
  `dedup_read`, yang menyentuh buffer lagi dan mengulang seluruh baca, maksimal 8 kali (sama dengan
  `read_retrying` untuk file biasa).
- `runtime_memory_note_write` sebelum dan sesudah baca (`Rasterizer::NoteAssetWrite`): sama dengan file biasa.
- **auto vs shared**, satu-satunya beda: di auto, baca pertama tiap pack untuk satu file yang dibuka game melakukan
  `open()` pack itu di FUSE. Itu terjadi sesudah buffer disentuh dan sebelum `pread`. Gagal → descriptor bersama. Data
  yang dibaca sama. Waktunya berbeda: auto ada open FUSE tambahan, shared tidak.
- **Celah yang ditemukan (auto saja, dugaan relevansi rendah):** kalau game menutup file sementara thread lain masih
  membacanya, `b4s_dedup_fds_close` menutup dan membebaskan descriptor pack di tengah baca. Baca itu bisa memakai
  memori yang sudah dibebaskan atau nomor fd yang sudah dipakai ulang. File biasa aman, karena kernel menahan file
  selama syscall. Mode shared juga rusak (hitam), jadi ini bukan penyebab tunggal. `B4S_DEDUP_LOG` mencatat kejadian
  ini (bagian 6). Kalau muncul, perbaikannya refcount pada `B4sDedupFds`.

**Metadata:** `dedup_stat` dibandingkan dengan `stat` file biasa di FUSE.

| Field | File index | File biasa |
|---|---|---|
| mode | mode `index.b4sd` tanpa bit tulis (HP: kemungkinan 0100440) | 0100660 |
| dev / ino | 0 / `0xB4000000 + n` | FUSE |
| waktu | mtime `index.b4sd` (detik) | waktu file |
| blocks | (size+511)/512 | f2fs |
| blksize | dari `index.b4sd` (FS sama) | sama |

Tidak ada yang dipakai runtime. Libc FreeBSD milik game hanya memakai `st_blksize` (sama) dan `S_ISREG` (sama).

**Lookup:** index dicek sebelum path host. Case, `//`, `./`, `/app0`, `/hostapp` dan path relatif sudah diuji. File
`BB_MODS_DIR` (`nativePS4/movie/RenderTargetTexture_ps4.rtex` di `files/mods`) tetap menang, dan file itu bukan file
index.

**Pembaca path host** (grep di `runtime/` dan `app/`):

- AvPlayer (`avplayer_android.cpp`, `avplayer_source.cpp`) lewat `runtime_file_translate`: hanya film, yang tetap file
  biasa;
- `shader_prepare.c`: `sa/PS4`, file biasa, dan tidak dipanggil app;
- `AppFiles.prepareMenuTargetMod`: `movie/RenderTargetTexture_ps4.rtex`, file biasa;
- NGS2 membaca header `.sspr` lewat `runtime_file_open`/`pread` (sadar dedup);
- trophy dan playgo lewat `runtime_file_open`.

Tidak ada yang membaca file index lewat path host. `runtime_file_translate` sekarang mencatat kalau itu terjadi.

**Folder kosong:** 324 folder di lite2 kosong, karena semua filenya masuk pack, mis. `rom/ui/tex/jpn/charasele_02`,
`rom/ui/pl/pl000`, `rom/em/em000`, `sound/voice_pick/m106_p104`. Pengekstrak `.7z` yang membuang folder kosong
menghilangkan folder itu di HP. File-filenya tetap disajikan (index dicek dulu). Hanya `stat`/`access`/listing folder
itu yang gagal, dan tanpa log (`stat` tidak mencetak `not found`). Pemilik baru mengecek ukuran file, belum folder.
`B4S_DEDUP_LOG` menghitung folder ini saat start.

## 4. Hipotesis, diurutkan

1. **Race di game karena waktu yang berbeda** (dugaan; didukung putih vs hitam menurut mode). Open/stat file index
   dijawab seketika dari memori, sedangkan file biasa di `/sdcard` butuh syscall FUSE. Baca pertama di mode auto lebih
   lambat (open pack). Game PS4 tidak pernah melihat open yang seketika. Uji: `B4S_DEDUP_DELAY_US` (run B).
2. **Byte yang diterima game berbeda di HP** (dugaan, lemah: pack dan index sama sha256-nya dengan PC, kode sama). Akan
   terlihat sebagai mismatch `B4S_DEDUP_VERIFY` (run A), termasuk kerusakan buffer oleh pihak GPU segera sesudah baca.
3. **Faktor di luar dedup:** cache pipeline hangat atau save dari sesi baik (bagian 1). Uji: run C, folder lengkap
   sekarang.
4. **Folder kosong hilang** di HP (bagian 3). Run A mencetak jumlahnya. Perbaikan cepat: buat foldernya, atau ekstrak
   ulang dengan folder kosong.
5. **Close di tengah baca** (mode auto, bagian 3). Run A mencetaknya kalau terjadi.

## 5. Terpisah: macet sesudah film `evp` yang dibuang (C6, bukan dedup)

- Terverifikasi: di user2/3/5, `nativePS4/movie/evp0xx_20.mp4` dibuka sebagai file kosong pengganti (open + close),
  `cs-bg_00` ditutup, lalu **tidak ada `sceAvPlayerAddSource`** (tidak ada baris `Runtime: AvPlayer …evp…`). Tidak ada
  probe panggung (`sa/PS4/m0xx_ex.arc not found`) seperti di sesi baik. Layar diam, 30 fps.
- Terverifikasi (disassembly v1.02): `rMovieOnDisk::load` (`0xd4d6e0`) hanya menyalin path dari stream. Ukuran file
  tidak dicek di situ, jadi tunggu itu ada di tempat lain (manajer film atau muat panggung). Model C6 di
  `tools/app/movietest` (AddSource dipanggil untuk file 0 byte) tidak cocok dengan HP untuk film `evp`.
- Diagnostik: dengan `B4S_DEDUP_LOG=1`, `fstat`/`stat` file film tercatat (`[MovieIO] do_fstat … size=0`), dan open
  sesudah film (file index) terlihat. Run A juga menunjukkan apakah panggung mulai dimuat.

## 6. Diagnostik yang dibangun (`runtime/b4s/dedupfs.[ch]`, `runtime/pcport/runtime_file.c`)

Semua switch dibaca saat start. Nilai kosong, `0` atau `off` = mati. Tanpa switch, jalur baca sama persis dengan
sebelumnya: satu cek flag per baca.

**`B4S_DEDUP_LOG=1`:**

- Saat start:
  - `Runtime: dedup: diagnostics on: … index mode …, block size …, mtime …; descriptor limit N (hard M)`;
  - `Runtime: dedup: N folders hold files of the index; K of them are not in the game folder: a, b, … (B4S_DEDUP_LOG)`.
- Per kejadian (dibatasi per jenis: open/close/listing 800, short 200, failed 200, pack 100, folder 100, verify 200;
  sisanya dihitung):
  - `dedup: open <guest> -> fd N: <path>, S bytes in K segments`;
  - `dedup: close fd N (<guest>): R reads, B bytes, read up to byte E of S`, untuk melihat apakah game membaca file
    sampai habis;
  - `dedup: short read <path> at O: asked A, got G (the file has S bytes)`;
  - `dedup: read <path> at O (A bytes) failed: <errno>`;
  - `dedup: read … a page of the game's buffer was protected (EFAULT); read again`;
  - `dedup: pack open N: <pack> -> descriptor D` (8 pertama) dan `dedup: opening <pack> failed (<errno>)` (setiap
    kegagalan);
  - `dedup: a file of the index was closed while its read at O (A bytes) was under way` (mode auto, bagian 3);
  - `dedup: folder listing <guest>: H entries in the game folder + I files of the index`;
  - `dedup: stat|access|open(<guest>): not in the game folder, but files of the index lie below it`;
  - `[MovieIO] do_fstat(fd, '<film>') -> size=…` dan `[MovieIO] do_stat('<film>') -> r, size=…`.
- **Ringkasan tiap 10 s** (thread `b4s:dedup-log`, karena app bisa dibunuh) dan saat keluar:
  - `dedup: summary every 10 s: files open N (most at once M; O opens, C closes); R reads, X MB, T ms per read, slowest
    … (<path> at O, A bytes); S short, F failed, P protected-buffer retries; under way U, the oldest for Z ms: <path>
    at …; pack descriptors …; process descriptors D of L; folders missing: K asked for; N lines left out`;
  - `dedup: summary …: the game's last opens, newest first: a <- b <- c <- d`.
  - Baca yang tidak pernah kembali terlihat sebagai "under way" dengan umur yang terus naik.

**`B4S_DEDUP_VERIFY=1`:**

- Open pertama tiap file index membaca seluruh file dengan **pembaca kedua**, lalu SHA-256-nya dibandingkan dengan
  index. Pembaca kedua berjalan linear lewat segmen (tanpa binary search), memakai descriptor bersama, dan membaca
  potongan ≤ 64 KiB. SHA-256-nya ditulis sendiri dan diuji terhadap OpenSSL.
  - Kalau sama dan LOG nyala: `dedup: VERIFY ok: <path> (S bytes, SHA-256 as in the index, T ms)`.
  - Kalau beda: pembaca game dan pembaca kedua dibandingkan → `… part first at file offset O` + segmennya (pack,
    offset pack, CRC-32). Kalau keduanya sama → `both readers read the same bytes: the packs hold other bytes …` + 16
    segmen pertama dengan CRC-32, untuk dicocokkan dengan pack di PC.
- **Setiap baca game** dari file index dibaca ulang dengan pembaca kedua, lalu dibandingkan dengan isi buffer game saat
  itu juga (sesudah `note_write`). Beda → `dedup: VERIFY: <path>: the game's read at O (A bytes) differs from a second
  reading, first at file offset X (game 0x.., second reading 0x..)` + segmennya.
- Karena pembaca kedua dicek dengan SHA-256 index, dan setiap baca game dicek dengan pembaca kedua, byte yang
  diterima game = isi asli.
- Ringkasan: `dedup: summary …: VERIFY: N files as in the index, M not; R reads of the game read again (X MB), D
  differed`.
- Mahal (tiap file dibaca ulang utuh sekali + setiap baca dua kali). Hanya untuk sesi diagnosis. Ini juga mengubah
  waktu: kalau layar jadi normal dengan VERIFY dan tidak ada mismatch, itu petunjuk ke hipotesis 1.

**`B4S_DEDUP_DELAY_US=<µs>`** (0-100000): open, stat dan access file index menunggu selama itu, meniru open file biasa
di FUSE.

**Selalu (bukan switch):** `dedup: <guest> was asked for by its host path …` kalau `runtime_file_translate` (pembaca
path host) meminta file index. Maksimal 16 baris. Sekarang tidak pernah terjadi.

## 7. Baris `env.txt` untuk HP

Run A (satu sesi menjawab bagian 4 nomor 2, 4, 5 dan memberi urutan muat). Folder lite2, mode bawaan auto. Lewati film
pembuka, masuk menu, lalu mode cerita sampai film `evp`; tunggu 1 menit. Kirim log walau app dibunuh, karena ringkasan
tercetak tiap 10 s.

```
B4S_DEDUP_LOG=1
B4S_DEDUP_VERIFY=1
```

Run B (kalau run A bersih: 0 mismatch, 0 failed, tidak ada yang under way lama, tidak ada folder hilang). Sama, tanpa
VERIFY, dengan jeda open:

```
B4S_DEDUP_LOG=1
B4S_DEDUP_DELAY_US=1500
```

Run C (kontrol tanpa dedup; env.txt kosong dari baris di atas). Folder lengkap `/storage/emulated/0/B4S/CUSA01159`
dengan app, cache pipeline dan save yang sekarang. Kalau ini juga putih, penyebabnya bukan dedup.

Catat di tiap run: warna layar di **layar mana** (judul, menu utama, pilih karakter, sesudah film `evp`).

## 8. Uji host (`tools/app/deduptest`, WSL Ubuntu 24.04)

- `run.sh` (gcc dan clang, ASan + UBSan): mode lama `default`, `shared`, `off`, `mods` tetap lulus. Mode baru:
  - `diag`: `B4S_DEDUP_LOG=1 B4S_DEDUP_VERIFY=1`;
  - `diag-shared`: yang sama dengan `B4S_DEDUP=shared`;
  - `diag-delay`: `B4S_DEDUP_LOG=1 B4S_DEDUP_DELAY_US=200`.
  Semua lulus, 0 failure. Warning baru: tidak ada; yang ada hanya `-Wformat-truncation` lama di `runtime_file.c`.
- Uji baru di selftest:
  - SHA-256 dedupfs = OpenSSL untuk 16 panjang, dalam potongan acak;
  - **pola baca game** (header 16 B, tabel 8 KB dibaca ulang dari 0, lalu potongan 32-256 KB berurutan sampai habis,
    lewat `pread` dan lewat `read()`+`lseek`, semua file sekaligus dari satu thread per file): byte = asli, dan setiap
    baca dicek ulang VERIFY: 0 beda;
  - buffer yang diubah 1 byte → VERIFY menemukannya di offset yang benar;
  - halaman buffer yang diproteksi → `-EFAULT`, tercatat, tidak ada baca yang tertinggal "under way";
  - folder index yang dihapus → hitungan start 1, `stat`/`access` tercatat, file di dalamnya tetap terbaca utuh;
  - `runtime_file_translate` file index → tercatat; file biasa → tidak;
  - satu byte data pack dirusak → cek utuh di open pertama melaporkan file itu, dengan "both readers read the same
    bytes" dan CRC-32 per segmen;
  - open = close di akhir, tidak ada baca yang tertinggal.
- **Data asli** (lokal, hanya dibaca di tempat): `dedup_test verify` folder lite2 terhadap dump asli `uroot`, -O2,
  dengan `B4S_DEDUP_LOG=1 B4S_DEDUP_VERIFY=1`, 8 baca acak per file, 4 thread:
  - lulus: 7.739 file (5.352 dari index, 16,60 GB; 2.387 file biasa), 0 beda, 736 listing folder sama;
  - VERIFY: **5.352 file sama dengan SHA-256 index, 0 tidak**; 164.472 baca dicek ulang (29,8 GB), **0 beda**. Jadi
    SHA-256 dan pembaca kedua tidak memberi alarm palsu pada data sungguhan;
  - LOG: 0 failed, 0 EFAULT; 28.529 baca pendek (semuanya melewati akhir file); 38.557 open pack, 0 gagal; paling
    banyak 6 descriptor pack sekaligus; 482 folder index, 0 hilang; ringkasan 10 s tercetak selama jalan;
  - waktu 1.098 s (dengan VERIFY; tanpa VERIFY dulu 781 s).

## 9. Build

- libmain dibangun di rn4qsla dari `~/ag/bgm/src`, sumber libmain staged yang dikirim (sha256 `3e42cd31…`: cheat
  trigger, kbase import hook, perbaikan NGS2). `runtime/`-nya sama md5 dengan worktree ini (1.728 file, 0 beda).
- Ditambah 3 file ini, di `~/ag/dedupwhite`, di bawah lock build bersama.
- Build penuh: 280 warning, sama dengan build sebelumnya. Di file yang disentuh hanya `_GNU_SOURCE` redefined yang sudah
  lama. Build akhir inkremental.
- Hasil: `libmain.so` stripped, 21.179.328 byte, sha256
  `ccb480de2b9c957b3e11cecd04ca5cf4435594fd0cd26fe8df34223af76ccdb6`. Tanpa switch, perilakunya sama dengan
  `3e42cd31…`.
- File itu ada di `out/libmain.so` di worktree `wt-dedupwhite`, tidak di-commit.
