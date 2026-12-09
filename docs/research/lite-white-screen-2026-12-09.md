# Layar putih B4S Lite dengan folder dedup (tahap 2), 2026-12-09

Lanjutan `lite-edition-2026-12-09.md` C8. Folder `CUSA01159-lite2` (9,36 GB; 5.352 file dari
`b4s-dedup/`, 2.387 file biasa) di POCO X6, app 1.1.0-lite (112), TurnipZ v0.5.0, Ringan 860x480.

"Terverifikasi" = dibaca di kode, log HP atau data. "Dugaan" = belum dibuktikan.

## Ringkasan

- **Akar masalah (terverifikasi, run A di HP + eboot): film yang dibuang, bukan dedup.**
  - Layar putih/hitam muncul sesudah memilih karakter di mode cerita. Saat itu game meminta intro panggung `evp…`,
    yang dibuang profil Lite.
  - Runtime menyajikan film yang hilang sebagai file pengganti **kosong**. Thread pemuat resource game mengambil ukuran
    file sesudah membukanya, lalu **menggagalkan resource kalau ukurannya 0** (`0xdc8316`). Manajer film menunggu
    resource itu selamanya. AvPlayer tidak pernah dipanggil, jadi klip pengganti kita tidak pernah diputar, dan panggung
    tidak dimuat.
  - Warna putih atau hitam hanya keadaan fade saat game berhenti.
  - Bagian 0.
- **Diperbaiki:** pengganti film yang hilang sekarang file kecil yang tidak kosong (94 byte teks). File film 0 byte di
  folder game juga mendapat pengganti itu. Lalu game memanggil AvPlayer dengan path film itu sendiri, dan AvPlayer
  memutar klip hitam 600 ms seperti dirancang di C6. `B4S_MOVIE_MISSING=off` tetap seperti dulu. Data lengkap tidak
  berubah, karena film yang ada tidak disentuh.
- **Dedup bersih:**
  - run A: VERIFY 7 file sama dengan index, 0 tidak; 1.240 baca dicek ulang, 0 beda; 0 short, 0 failed;
  - PC: 5.352 file dan 164.472 baca, 0 beda.
- **Analisis dan hipotesis lama** (bagian 1-4: race waktu, cache pipeline, folder kosong) ditulis sebelum run A dan
  tetap di sini sebagai catatan. Diagnostik dedup (bagian 6) tetap ada, mati bawaan.

## 0. Akar masalah: film `evp` yang dibuang (run A, 2026-12-09)

**Log run A** (`build/phone-logs/20261209-lite-runA/game.log`: app 1.1.1-dev3-lite, lite2, auto, LOG + VERIFY;
terverifikasi):

- 553: `/app0/nativePS4/movie/evp015_20.mp4 is missing: opened as an empty file`.
- 554-556: `do_open` → `do_fstat -> size=0` → `do_close`.
- Sesudahnya tidak ada `Runtime: AvPlayer …evp015_20…`, tidak ada klip pengganti, dan tidak ada muat panggung. Open
  terakhir game: `bgm_system.sspr <- evp015_20.mp4`. Pemilik: layar putih/hitam mulai sesudah memilih karakter di mode
  cerita.
- Film yang ada (`op_01`, `cs-bg_00`) memakai pola yang sama (open, fstat dengan ukuran asli, close), lalu langsung
  AddSource.
- Dengan data lengkap, `evp037_20` (log `20261208-audio46-A`) dan `op_02` (`20261208-x7-lat-a1`) juga open → close →
  AddSource.

**Kode game** (eboot v1.02, disassembly; terverifikasi):

- Manajer film meminta resource (`0x986f90`, path `movie\%s`) bertipe **rMovieOnDisk**. Objek DTI `0x1520558` dibuat
  di `0xd4db49` dengan nama `rMovieOnDisk`; `0x98709c` adalah `sResource` create.
- Tabel film manajer (`0x13c2050`, 164 entri) berisi 61 `evs`, 43 `evm`, `op_01`, `op_02` dan `end_02`.
- Thread "Resource Loader" (`0xdc7ea0`) untuk setiap resource dari file:
  - buka stream (`0xdc82f6`), cek terbuka (`0xdc82fe`);
  - **ukuran file** `0xdc830d` (`fstat` di log) → `[res+0x5c]`;
  - `0xdc8316 test eax,eax / je` → **ukuran 0 = gagal** (`[res+0x54] |= 0x10`), tanpa memanggil `load`;
  - kalau tidak 0: `load` (vtable `+0x58`), lalu tutup.
- `rMovieOnDisk::load` (`0xd4d6e0`) hanya menyalin path dari stream dan tidak membaca isi file. Log juga tidak pernah
  menunjukkan read untuk mp4.
- Resource gagal = manajer menunggu di state 1 selamanya. Ini sama dengan film yang benar-benar hilang (C6). Jadi file
  pengganti kosong sama buruknya dengan tidak ada file.
- **Koreksi untuk C6:** model `tools/app/movietest` dulu menganggap file 0 byte lolos sampai AddSource. Itu salah. File
  0 byte gagal di pemuat.

**Kenapa putih/hitam:** game terus 30 fps dalam fade menuju panggung yang tidak pernah dimuat. Warnanya bergantung pada
saat berhenti, bukan pada mode dedup.

**Perbaikan** (`pcport/runtime_file.c`, `B4S_MOVIE_MISSING=skip`, bawaan):

- **Film yang hilang** dibuka, di-stat dan lolos `access()` sebagai `<user>/b4s-missing-movie.stand-in`: 94 byte teks,
  baca-saja, dibuat ulang tiap start. File lama `b4s-missing-movie.empty` dihapus.
  - Pemuat melihat ukuran > 0 dan memanggil `rMovieOnDisk::load`, yang hanya menyimpan path.
  - Manajer membuat uMovie, dan uMovie memanggil `sceAvPlayerAddSource` dengan path film itu sendiri.
  - AvPlayer membuka path host film itu, yang tidak ada → "missing" → klip hitam senyap 600 ms (18 gambar). Game
    lanjut.
  - Isi pengganti tidak pernah dibaca oleh siapa pun.
- **File film 0 byte** yang ada di folder game (`reduce.py --movies empty`) mendapat pengganti yang sama, lewat `open`
  dan `stat`. AvPlayer memutar klip untuk file kosong ("an empty file"), jadi jalurnya sama.
- `B4S_MOVIE_MISSING=off`: film hilang = `ENOENT` dan file kosong tetap kosong, seperti dulu.
- **Data lengkap tidak berubah:** film yang ada dan tidak kosong tidak pernah disentuh. Kode baru hanya berjalan
  untuk film yang hilang atau 0 byte, dan semua film game ≥ 4,8 MB.

**Jenis film yang dibuang profil `cutscenes`:**

| Jenis | Jalur sampai AddSource | Status |
|---|---|---|
| `evp` (intro panggung, 40) | manajer → rMovieOnDisk → pemuat (cek ukuran) | **terverifikasi di HP**: macet dengan pengganti kosong (run A); open → close → AddSource dengan data lengkap |
| `evs` (cutscene cerita, 61), `evm` (event, 43) | tabel manajer `0x13c2050` → rMovieOnDisk → pemuat | terverifikasi di kode; belum pernah terlihat di log HP |
| `op_02`, `end_02` | tabel manajer → rMovieOnDisk → pemuat | kode terverifikasi; `op_02` dengan data lengkap terlihat di HP (open → close → AddSource) |
| sesudah AddSource: klip 600 ms sampai game lanjut | AvPlayer C6 + model uMovie | **dugaan**: hanya model PC; belum pernah berjalan di HP |

**Uji PC:**

- `tools/app/movietest/run.sh`: gcc dan clang, ASan + UBSan.
- Model manajer sekarang memakai cek ukuran pemuat: open, fstat, ukuran 0 = resource gagal, lalu close.
- `skip`:
  - film hilang (`evs000_001_50`), file 0 byte (`empty.mp4`), file rusak, 1 gambar, dan 1 gambar + 5 s suara: semua
    selesai sebagai klip (18 gambar) dalam 0,9-3 s, dengan dan tanpa suara;
  - latar menu yang hilang berulang.
- `off`: film hilang dan file 0 byte macet di state 1; film 1 gambar macet di state 5.
- Lapisan file: film hilang di-stat, di-fstat dan dibaca sebagai pengganti 94 byte; file 0 byte mendapat pengganti
  dengan `skip`, dan tetap 0 byte dengan `off`.
- Semua lulus.
- **Dengan `runtime_file.c` lama** (pengganti kosong), model yang sama gagal di mode `skip` (0 gambar, tidak selesai),
  seperti di HP.
- `tools/app/deduptest/run.sh` (7 mode) tetap lulus.

**Uji HP** (folder lite2, env.txt tanpa baris khusus; `B4S_DEDUP_LOG=1` boleh untuk log yang lebih jelas):

1. Mode cerita, pilih karakter. Intro panggung dilewati: ±1-2 s hitam, lalu panggung dimuat dan battle mulai.
2. Di log, harus ada:
   - `Runtime: /app0/nativePS4/movie/evp0xx_20.mp4 is missing: opened as a 94-byte stand-in …`;
   - `[MovieIO] do_fstat … -> size=94` (dengan LOG);
   - `[AvPlayer] cannot open /app0/nativePS4/movie/evp0xx_20.mp4 …`;
   - `Runtime: AvPlayer /app0/nativePS4/movie/evp0xx_20.mp4: missing; played as a 600 ms black, silent clip
     (B4S_MOVIE_MISSING=skip)`;
   - lalu open arsip panggung dan probe `sa/PS4/m0xx_ex.arc -> not found` seperti sesi biasa.
3. Lanjutkan cerita sampai cutscene `evs`/`evm` pertama, dan sampai ending kalau bisa. Masing-masing harus berupa ±1-2
   s hitam lalu lanjut.
4. Free Battle tetap jalan, dan folder lengkap tetap memutar film seperti biasa (tidak ada baris "stand-in").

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

## 4. Hipotesis sebelum run A (selesai: nomor 1-5 bukan penyebab, lihat bagian 0)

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

## 5. Macet sesudah film `evp` yang dibuang (catatan sebelum run A)

Sebelum run A, sesi user2/3/5 sudah menunjukkan open + close film `evp` pengganti, lalu tidak ada AddSource dan tidak
ada muat panggung. `rMovieOnDisk::load` sendiri tidak mengecek ukuran. Run A menunjukkan `fstat -> size=0`, dan pemuat
resource (`0xdc8316`) ternyata yang menolak file 0 byte. Inilah akar masalahnya: bagian 0.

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

## 7. Baris `env.txt` untuk HP (rencana sebelum run A; run A sudah dijalankan, run B/C tidak perlu lagi)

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
- Build pertama (diagnostik saja, commit `adc8893`): sha256 `ccb480de…ccdb6`, 21.179.328 byte.
- **Build dengan perbaikan film** (diagnostik tetap ada, mati bawaan): `libmain.so` stripped, 21.180.032 byte, sha256
  `4514f960aba7dc0f816264960847936b8c0041806914bd22feab6d03526c173e`. Isinya `3e42cd31…` + diagnostik dedup + pengganti
  film yang tidak kosong.
- File itu ada di `out/libmain.so` di worktree `wt-dedupwhite`, tidak di-commit.
