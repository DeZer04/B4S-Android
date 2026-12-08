# Rencana Patch Indo untuk B4S (8 Desember 2026)

Tujuan: menerjemahkan Sengoku Basara 4 Sumeragi (PS4, CUSA01159, Jepang, update 01.02) ke bahasa Indonesia untuk
B4S-Android, seperti "Full Patch Indo" di Utage. Patch dibangun di HP dari file milik pemain sendiri. Tidak ada file
game yang dikirim.

**Cara kerja dokumen ini:**
- Riset dan perencanaan saja: tidak ada kode yang diubah, tidak ada build, tidak ada adb/HP, tidak ada commit,
  tidak ada unggahan, agy tidak dijalankan.
- Data game dibaca langsung di `F:\PS4\CUSA01159\uroot` (v1.02 hasil gabung). Tidak ada data game yang disalin ke
  repo.
- Angka di bagian 1 berasal dari skrip Python baca-saja di folder scratch sesi ini (Lampiran A). Skrip itu
  membaca header ARC dan membuka entri pesan di memori. Hasilnya hanya statistik dan contoh pendek.
- Utage disurvei baca-saja, oleh subagen.
- Riset web untuk tool publik.
- "(dugaan)" = belum dibuktikan.

**Singkatan path:**

| Singkatan | Path |
|---|---|
| tanpa awalan (`runtime/…`, `docs/…`, `tools/…`) | repo B4S `F:\basara_work\B4S-Android\` |
| `B:` | `F:\basara_work\B4S-Android\app\src\main\java\io\github\dezer04\b4s\` |
| `G:` | `F:\PS4\CUSA01159\uroot\` (game milik owner, hanya dibaca) |
| `KX/` | `F:\basara_work\Basara-4-Sumeragi-Native-PC\` (port PC krixsan) |
| `UA:` | `F:\basara_work\U3Wii-Android\app\src\main\java\io\github\dezer04\sb3utage\` |
| `UT/` | `F:\basara_work\U3Wii-Android\tools\` |
| `UTG/` | `F:\utage\` (repo terjemahan Utage) |
| `BS/` | `D:\basara_scratch\english_patch\` |

---

## Ringkasan

1. **Semua teks dialog dan UI ada di file pesan GMD MT Framework.** File itu ada di dalam arsip `.arc`.
   - Formatnya sudah terurai penuh: ARC v7 little-endian, GMD versi `0x00010302` dengan label 64-bit.
   - 3.089 file GMD unik terbaca 100 %, dan ukuran hasil parse cocok sampai byte terakhir.
2. **Jumlah teks:** ±27.800 baris unik, ±790 ribu karakter Jepang. Dihitung setelah kode suara/wajah dibuang dan
   duplikat digabung.
   - UI/menu: 3.962 baris (106 ribu karakter).
   - Drama cerita: 2.744 baris (82 ribu karakter).
   - Dialog battle: 21.059 baris (602 ribu karakter).
3. **Font game sudah punya semua huruf Latin.**
   - `BSR4Font_ps4` berisi 3.961 glyph, termasuk semua 95 karakter ASCII, proporsional (A=40 px, i=24 px,
     kana=52 px), plus `… ‘ ’ “ ”`.
   - Bahasa Indonesia tidak butuh huruf beraksen, jadi **font tidak perlu diubah**. Ini kebalikan Utage, yang harus
     membangun ulang font.
4. **Judul menu besar, nama, peta dan halaman manual adalah gambar.** Ada 3.593 tekstur `ui\tex\jpn\…`, 1,97 GB
   setelah dekompresi. Ini Fase 4 (opsional).
5. **Cutscene dan film tidak punya teks sama sekali.**
   - 154 film `.mp4` (8,6 GB) tanpa trek subtitle dan tanpa subtitle yang menempel di gambar.
   - Demo real-time di `demo/*.arc` hanya punya trek suara.
   - Patch Inggris Indra ("cutscene 100 %", 6,4 GB) kemungkinan besar meng-encode ulang film dengan subtitle
     menempel (dugaan).
   - Untuk kita: subtitle film = overlay B4S + transkrip suara. Ini Fase 5 (riset).
6. **Ada 39 pesan sistem di executable** (save data, trofi, DLC, jaringan). Bisa ditambal di tempat lewat
   mekanisme `--patches` yang sudah ada.
   - Teks Jepang UTF-8 memakai 3 byte per huruf, jadi terjemahan Latin biasanya muat di ruang yang sama.
7. **Tool publik:** Kuriimu2 (GPL-3.0) membaca ARC LE dan GMD bertata letak yang sama ("V2Mobile"). Tapi tidak ada
   tool yang menyatakan mendukung SB4 PS4.
   - Saran: tool Python sendiri yang kecil (Lampiran A sudah jadi prototipe baca), Kuriimu2 hanya untuk cek silang.
8. **Pengiriman:** file patch sendiri `B4STXT1` berisi teks Indonesia, nomor string dan SHA-256 file sumber, tanpa
   teks Jepang.
   - HP membangun ulang GMD dari file pemain (mode folder atau `.pkg`).
   - **Masalah utama penyimpanan:** pesan battle tersebar di 3.019 arsip panggung yang juga berisi tekstur. Kalau
     arsip disalin utuh ke folder mod, butuh ±7,1 GB.
   - Solusinya overlay "sambung" di `runtime/pcport/runtime_file.c`: header baru + entri baru ditempel ke file asli.
     Kebutuhan ruang ±80 MB.
9. **Alur terjemahan memakai ulang Utage:**
   - TSV satu baris per segmen unik;
   - batch agy `in/`→`out/`, dengan Claude mengambil alih saat kuota agy habis;
   - impor yang menolak tag/glyph salah;
   - `check.py` dengan overflow 0 dan catatan `ragu:`.
   - Aturan gaya Indonesia Utage (romaji Hepburn tanpa makron, honorifik dipertahankan, nama jurus/senjata/item dalam
     romaji, register per karakter) dipakai apa adanya. Ditambah glosarium khusus SB4 (bagian 4).
10. **Fase:**
    - 0: alat + uji pseudo-lokalisasi di Poco;
    - 1: UI;
    - 2: drama cerita;
    - 3: battle + sisanya;
    - 4: tekstur (opsional);
    - 5: subtitle film (riset).
    - Perkiraan kasar 20–26 hari kerja (±4–5 minggu) untuk Fase 0–3 (perhitungan di bagian 3). Fase 4 terpisah.
11. **Batas hukum:** jangan pernah mengirim atau meng-host file game atau patch pihak ketiga (Indra, MrGredy, PKG
    "Mod.English"), dan jangan menyalin terjemahan mereka. Teks sumber Jepang tidak masuk ke repo publik.
12. **Keputusan owner** ada di bagian 5.3: cakupan rilis pertama, mode pengiriman, repo privat untuk teks,
    hosting, tekstur, subtitle film, dan penyebutan agy/AI di dokumen publik.

---

## 1. Inventaris teks dan format

### 1.1 Arsip ARC

| Fakta | Bukti |
|---|---|
| 6.324 file `.arc` di game. Ada juga 1.248 `.sspr`, 153 `.mp4` dan 119 `.stqr` | `find … \| uniq -c` di `G:` |
| Header `ARC\0`, versi `0x0007` (u16), jumlah entri (u16). Lalu entri 80 byte: nama 64 byte (`\` sebagai pemisah, tanpa ekstensi), hash tipe u32, ukuran terkompresi u32, ukuran asli u32 (bit 30 = flag `0x40000000`), offset u32 | hexdump `G:nativePS4/rom/ui/aTitle.arc` dan `ui/shop.arc` (`4152 4300 0700 0500 …`) |
| Isi entri: zlib (`78 9c`). Data langsung setelah tabel, tanpa padding (offset pertama `shop.arc` = 8 + 5×80 = `0x198`) | hexdump yang sama |
| Little-endian, karena PS4 x86-64 | idem |
| Pemindaian 203.531 entri di 6.324 arsip: 0 rusak, 0 gagal | `arcscan.py` |
| Tipe pesan GMD = hash `0x242BB29A` (magic `GMD\0`). Font GFD = `0x2D462600`. Tekstur TEX = `0x241F5DEB` | `arcscan.txt` |

B4S sendiri sudah membaca format header MT Framework (RTX) di `B:AppFiles.java:629-633`.

### 1.2 Pesan GMD

**Tata letak**, terbukti pada 3.089/3.089 file. Ukuran hasil hitung sama dengan ukuran file, tidak ada yang
meleset (`gmdscan.py`):

| Offset | Isi |
|---|---|
| `0x00` | `GMD\0` |
| `0x04` | versi `0x00010302` |
| `0x08` | bahasa = 0 (Jepang) untuk semua file |
| `0x0C` | u64 (hash/tidak diketahui) |
| `0x14` | jumlah label |
| `0x18` | jumlah string |
| `0x1C` | ukuran blok label |
| `0x20` | ukuran blok string |
| `0x24` | panjang nama |
| `0x28` | nama + NUL |
| setelahnya | entri label 32 byte (`index, hash1, hash2, pad, u64 offset label, u64 link`) |
| setelahnya | 256 bucket u64 (hanya kalau ada label) |
| setelahnya | blok label |
| setelahnya | blok string: UTF-8, diakhiri NUL, baris baru `\r\n` |

**Catatan format:**
- Kuriimu2 menyebut tata letak label ini `GmdEntryV2Mobile` (bagian 1.11).
- Tidak dienkripsi: teks Jepang terbaca langsung.
- Jumlah label bisa lebih kecil dari jumlah string. Contohnya `msg_m001_00_jpn` punya 94 label dan 1.590 string.

**Akibat untuk pembangunan ulang:** label dan bucket tidak berubah. Cukup ganti blok string dan tulis ulang
`ukuran blok string` di `0x20`. Format ini sederhana.

**Duplikat:**
- Ada 3.215 entri GMD dengan 3.089 nama unik.
- 88 nama muncul di lebih dari satu arsip, misalnya `msg_rule_list_jpn` di 7 arsip dan `msg_battle_prepare_jpn` di 6.
- Isi salinannya selalu identik ("names with >1 distinct content: 0").
- Semua salinan harus ditambal sama, karena belum diketahui arsip mana yang dimuat duluan (dugaan).

### 1.3 Kategori teks

Hitungan "baris TM" = string unik setelah `<VREQ…>`, `<IDFC…>` dan `<IDFO>` dibuang (kode suara/wajah adalah
konteks, bukan teks). Tag di dalam kalimat tetap dihitung. String yang hanya ASCII/placeholder tidak dihitung
(`tmcount2.py`, `gmdcat.py`).

| Kategori | Nama file (arsip) | File GMD | Baris TM | Karakter JP | Lebar baris maks (px font) | Baris maks per string |
|---|---|---|---|---|---|---|
| **UI/menu** | `msg_battle_prepare`, `msg_config`, `msg_mode`, `msg_test` (teks menu, meski namanya "test"), `msg_skill_list`, `msg_wep_name/info`, `msg_cos_list`, `msg_keihin_list`, `msg_mei_info`, `msg_bgm_voice_list`, `msg_dlc`, `msg_gallery_*`, `msg_messenger`, `msg_name`, `msg_mission_*`, `msg_rule_list`, `msg_stage`, `msg_bonus`, `msg_series_*`, `msg_win_require`, `msg_tact_achieve`, `msg_plinfo`, `msg_item_list`, `msg_system` (di `game_common.arc` dan `ui/*.arc`) | 31 | **3.962** | 106 rb | 2.110 (`msg_skill_list`); kebanyakan 1.000–1.800 | 1–6 |
| **Drama cerita** (percakapan berpotret di mode cerita 戦国創世, 40 karakter) | `msg_drama00…41_jpn` (`pl/plNNN/plNNN.arc`) | 40 | **2.744** | 82 rb | 1.352 (26 huruf penuh) | 3 |
| **Dialog battle** (subtitle bersuara saat bertempur, laporan "50人撃破！", tujuan misi) | `msg_mNNN_PP_jpn` (`st/stNNN/mNNN/mNNN_PP.arc` dan `stNNN_NNN.arc`) | 1.802 | **19.523** | 595 rb | 1.456 | 3 (dugaan: string yang tercatat 11 baris adalah beberapa segmen suara dalam satu string) |
| Varian battle per bagian `pNNN` (arti "p" belum pasti, dugaan: bagian misi) | `msg_mNNN_pNNN_PP_jpn` (`…/pNNN/*.arc`) | 1.217 | 1.230 tambahan | 37 rb | 1.300 | 3 |
| **Total** | | **3.089** | **±27.800** | **±790 rb** | | |

**Detail lain:**
- Placeholder `Invalid Message` mengisi 2.497.297 dari 4.599.462 slot string. Biarkan apa adanya, karena di file
  battle slot kosong juga terisi placeholder ini.
- 58.854 dari 64.765 string mentah bersuara (`<VREQ …>`).
- Contoh isi:
  - UI: `決定` (`msg_battle_prepare` #0), `ボイスのボリュームを調節します`;
  - drama: `<VREQ 0 4096 2>\r\n<IDFC 0>天下創世…乱世の幕開け、か…` (`msg_drama00` #0);
  - battle: `<VREQ 2023 23 38>\r\n俺が兵法を学んだのは…今、この時の為か…！` (`msg_m001_00` #53).
- Label menu memakai nama yang jelas (`TEXT_00`, `CONFIG_SC`, `KILL_COUNT_REPORT`, `STEAL_CAMP_REPORT`…; daftar dari
  `gmdlabels.py`).
- Teks yang **tidak** perlu diterjemahkan:
  - komentar pengembang di parameter aksi (`actorParam`, `script\m001_000`, `plan\dmt\list`; 2.645 potongan
    teks, `jpscan.py`). Teks ini tidak tampil di layar;
  - file `mgi` (`ui\msg\mgi\*`, 3.256 file XFS): hanya metadata `mVoiceID`, `mPriority`, `mAutoDelete` dan
    sejenisnya, tanpa teks (`sdlstr.py`).

### 1.4 Tag kontrol di dalam string

Hasil hitung `gmdscan.py` untuk semua GMD unik:

| Tag | Jumlah | Arti (dugaan dari isi) | Aturan terjemahan |
|---|---|---|---|
| `<VREQ a b c>` | 2.023.658 | permintaan suara. `b` kemungkinan nomor karakter (23 = Katakura Kojuro di `msg_m001_00` #53), `c` nomor baris | jangan diubah, tetap di awal segmen |
| `<IDFC n …>`, `<IDFO>` | 1.369 / 155 | potret wajah di drama | jangan diubah |
| `<COL RRGGBBAA>…</COL>` | 58.210 | warna | jumlah dan urutan sama, isinya boleh pindah posisi kata |
| `<NAME 0 A>` | 4.000 | sisipan nama (contoh `<COL FF6666FF><NAME 0 A></COL>陣地占領！`) | wajib ada. Susunan kalimat Indonesia menyesuaikan ("Markas <NAME 0 A> direbut!") |
| `<SIZE n>…</SIZE>` | 1.226 | ukuran huruf lebih kecil (misalnya `～DISCO BASARA mix～`) | boleh dipakai untuk teks panjang, setelah diuji |
| `<PLNM …>` | 2 | nama pemain | jangan diubah |

**Risiko:** port PC sudah menambal crash "font stack index overflow" pada dialog Jepang
(`KX/launcher/basara4_patches.py:12,82-86`). B4S memasangnya secara default (`tools/bbprobe/make_patches.py:4,751-753`).
- Dugaan: tumpukan tag di renderer font berukuran tetap.
- Aturannya: tag tidak boleh bertambah atau bersarang lebih dalam. Uji juga string yang panjang (Fase 0).

### 1.5 Teks di tekstur

3.593 tekstur unik berada di folder `jpn`, 1,97 GB setelah dekompresi, di 4.269 arsip (`texjpn.py`). Grup terbesar:

| Grup (`ui\tex\jpn\…`) | Tekstur | Isi (dugaan dari nama/arsip) |
|---|---|---|
| `waza_image`, `waza`, `wbsr` | 361 / 41 / 164 | gambar dan nama jurus per karakter |
| `sr_stage`, `stage`, `st_m`, `teki`, `hi_stage*`, `nenpyo_stage*` | 227 / 97 / 97 / 96 / 185 / 135 | nama panggung dan musuh |
| `nenpyo_text`, `nenpyo_face`, `nenpyo_pos` | 194 / 120 / 40 | teks kronologi "創世年表" |
| `cp_map`, `cd`, `evi`, `cp_multi` | 124 / 91 / 96 / 29 | peta dan papan misi di battle |
| `evp`, `evm` | 84 / 61 | gambar cerita di event |
| `id_name`, `id_face*`, `cp_name_*`, `sr_name_*`, `gallery_name_*` | ±400 | nama karakter dan pasukan (kaligrafi) |
| `mode`, `title`, `setup`, `common`, `settei`, `system`, `pause`, `result`, `rulepanel`, `mission`, `coinshop` | 24 / 13 / 26 / 24 / 7 / 21 / 2 / 6 / 20 / 37 / 10 | **judul dan tombol menu** |
| `manual` | 30 (110 MB) | halaman panduan/tutorial dalam bentuk gambar |

**Format tekstur:**
- Header `TEX\0` versi `0x9d`, sama di 3.593 tekstur.
- Contoh `hud_002_ID_HQ_ps4`: 1024×512, 1 mip, kode format `0x2a`.
- Kode format, tiling GNM PS4 (dugaan: ter-tile) dan cara encode ulang belum diteliti.

**Akibatnya:**
- Teks GMD menerjemahkan semua bantuan, deskripsi dan dialog.
- Judul mode besar (戦国創世, 自由合戦…) tetap Jepang sampai Fase 4. Ini cocok dengan catatan bahwa patch Inggris yang
  ada "menu 0 %" (`docs/research/fitur-tambahan-2026-12-08.md:259-266`).

### 1.6 Teks di executable

- `build/out/boot-linked.bin` (hasil link dari eboot milik owner) berisi 3.511 string UTF-8 berhuruf Jepang.
- Kebanyakan adalah nama parameter pengembang. Hanya **39 yang berbentuk pesan** (1.818 karakter), contohnya:
  - `セーブデータの保存に失敗しました。`
  - `新しいセーブデータを作成しなければゲームを進めることができません。`
  - `ダウンロードに失敗しました。\nダウンロードを中止しますか？`
- Bisa ditambal di tempat: data saja, sebagai patch byte lewat loader (`tools/bbprobe/make_patches.py`). Lapisan
  beberapa file patch sudah ada (`make_patches.py:20-21`).
- Belum dicek: dialog mana yang benar-benar tampil di B4S. Sebagian bisa dijawab otomatis oleh HLE (dugaan).

### 1.7 Film dan cutscene

| Grup | File | Ukuran |
|---|---|---|
| `evs*.mp4` (event cerita) | 59 (+2 gabungan) | 6,2 GB (+0,24) |
| `evm*.mp4` | 42 (+1) | 0,81 GB |
| `evp*.mp4` | 40 | 0,56 GB |
| `op_*`, `end_*`, latar menu, `route_*` | 9 | 0,7 GB |

- `ffprobe`: hanya trek AAC dan H.264 1920×1080, **tidak ada trek subtitle** (`evs000_001_50.mp4`,
  `evm009_50.mp4`).
- Sampel frame (detik 45 dan 70 dari `evs000_001_50`, detik 8 dari `evm009_50`) menunjukkan karakter berbicara
  tanpa subtitle menempel. Frame dihapus setelah dilihat.
- Demo real-time (`demo/evf|evm|evp|evs/*.arc`, 444 arsip) tidak berisi GMD. Scheduler-nya (`SDL`) hanya punya trek
  `Sound`, `MotionCamera` dan sejenisnya, tanpa trek pesan (`sdlstr.py`).
- **Kesimpulan:** dialog cutscene hanya ada sebagai suara.
  - Patch Indra ("Cutscene … English 100 %", 6,4 GB, menyertakan update 01.02) dan PKG "Mod.English" di `F:\`
    (6,69 GB, padahal update resmi 28,8 MB) kemungkinan besar berisi film `evs` yang di-encode ulang dengan
    subtitle Inggris menempel (dugaan dari ukuran: `evs` = 6,2 GB).

### 1.8 Font dan batas lebar

**Font** (`gfd.py`, `gfd2.py`): satu font, `ui\font\BSR4Font\BSR4Font_ps4` di `game_common.arc`.
- Format GFD versi `0x00010C06`, 2 halaman tekstur, 3.961 glyph.
- Tiap glyph berukuran 16 byte: kode Unicode u32, lalu 12 byte posisi dan lebar.

| Cek | Hasil |
|---|---|
| ASCII 0x20–0x7E | **lengkap 95/95**. Termasuk `# & [ ] \`, yang di Utage tidak tersedia |
| Lebar (advance) | proporsional: `A`=40, `a`=37, `i`=24, `W`=49, `m`=46, spasi=29. Rata-rata huruf Latin 37,6 px, kana/kanji 52 px |
| Tanda baca tambahan | `… ‘ ’ “ ” × ÷ °`, plus huruf penuh-lebar 0–9, A–Z, a–z |
| Huruf beraksen (é, ñ…) | tidak ada. Bahasa Indonesia tidak membutuhkannya |
| Huruf di teks asli yang tidak ada di font | 0 |

**Batas lebar** (`linestat.py`, dihitung dengan advance font asli):
- Baris Jepang terpanjang: battle 25 huruf penuh = 1.300 px (p95), drama 26 huruf = 1.352 px, kebanyakan UI 18–40
  huruf.
- Lebar yang sama memuat ±35 huruf Latin.
- Teks Indonesia biasanya ±1,7× jumlah huruf Jepang. Itu batas Utage (`UTG/docs/TL_AGENT.md:16-17`), dan sama
  dengan ±1,23× lebar.
- **Banyak string akan butuh lebih banyak baris.** Contohnya drama 3 baris bisa menjadi 4.

**Belum diketahui:**
- apakah game membungkus baris otomatis (dugaan: tidak, karena semua string Jepang memakai `\r\n` eksplisit);
- berapa baris yang muat di tiap kotak.

Keduanya diukur di Fase 0. Aturan bawaan meniru Utage (`UTG/tools/wrap.py:6-7`): batas lebar per file = baris Jepang
terpanjang di file itu, dihitung dengan advance font asli. Pengecualian per kotak dicatat dalam tabel.

### 1.9 Patch Inggris pihak ketiga (hanya sebagai informasi)

**Halaman Indra Constantine:**
- Cakupannya "Cutscene … 100 %, Dialog All Rute 100 %, All Menu 0 %".
- Bentuknya PKG untuk PS4 HEN yang menyertakan update 1.02, berukuran 6,4 GB.
- Statusnya "BETA, FREE & Not For SALE", "Discontinued".
- Kreditnya menyebut "FanTranslatorsInternational (GitHub repo)" dan "MT Framework SDK".
- Sumber: https://www.indrasundanese.com/2022/12/11/sengoku-basara-4-sumeragi-aniversary-edition-patch-english-ps4/

**PKG "Mod.English" di PC owner:**
- Memberi `boot-linked.bin` yang sama dan 7.927 file (`docs/research/launcher-pkg.md:104-106`).
- Isinya belum didaftar: B4S hanya punya pembaca pkg di Java (`tools/app/pkgtest/PkgTest.java`, perintah
  `manifest-pkg` + `diff`, baris 104-120), dan menjalankannya butuh kompilasi.
- Kalau owner mau tahu arsip mana yang diubah Indra (hanya daftar nama dan hash, bukan isinya), perintah itu bisa
  dijalankan nanti. Ini tidak wajib.

**Port PC krixsan** tidak punya alat teks game:
- terjemahannya hanya untuk menu overlay ImGui, termasuk bahasa Indonesia (`KX/gpu/shim/bbport_menu_es.cpp:95-169`);
- dan launcher 7 bahasa (`KX/CHANGELOG.md:6`).

### 1.10 Bahasa lain di data

Semua GMD berakhiran `_jpn` dengan kode bahasa 0. Tidak ada salinan Inggris resmi yang bisa dijadikan rujukan.

### 1.11 Tool publik MT Framework

| Tool | Status | Cocok untuk SB4 PS4? |
|---|---|---|
| **Kuriimu2** (FanTranslatorsInternational, GPL-3.0) https://github.com/FanTranslatorsInternational/Kuriimu2 | plugin `plugin_mt_framework`: `Archives/MtArcSupport.cs` (ARC little-endian versi 4/7/8/0x10/0x11, entri 0x50), `Text/GmdSupport.cs` (struktur `GmdEntryV2Mobile` = label 64-bit seperti SB4), `GFDv1/GFDv2`, `Images` | Tata letaknya sama dengan hasil parse kita. Tapi `GmdControlCodeProcessor.Write` masih "TODO", dan saat menulis ARC v7 ia meratakan offset ke `0x8000`, padahal arsip SB4 tidak memakai padding. **Pakai hanya untuk cek silang.** Kodenya jangan disalin: GPL-3.0 tidak cocok dengan B4S GPL-2.0-or-later tanpa mengubah lisensi |
| Gibbed.MT https://github.com/gibbed/Gibbed.MT | unpack/pack `.arc`, "Experimental" | tidak disebut untuk PS4 |
| beeequeue/gmd (dari onepiecefreak3/GMDConverter) https://github.com/beeequeue/gmd | CLI/lib GMD untuk MH Generations Ultimate | tata letak lain (dugaan). Tidak perlu |
| ARC unpacker/repacker (moddb) | RE5/RE6, DD, DMC4 | tidak disebut untuk SB4 |

**Kesimpulan:** format yang kita butuhkan (ARC v7 LE + GMD + GFD) sudah terurai dan terbukti pada seluruh data.
Tool Python sendiri (±400 baris, dari Lampiran A) lebih aman dan bisa diulang daripada bergantung pada tool lain.

### 1.12 Yang belum diketahui (dibuktikan di Fase 0)

1. Apakah game memuat GMD/ARC yang diubah dari overlay `BB_MODS_DIR`. Dugaan kuat ya:
   - menu RT mod sudah memakai jalur ini (`B:AppFiles.java:610-649`, `B:GameActivity.java:195-198`);
   - patch Indra mengganti arsip di PS4 dan berjalan.
2. Pembungkusan otomatis, jumlah baris per kotak, dan teks yang terpotong.
3. Apakah teks panjang memicu crash "font stack" (bagian 1.4).
4. Kalau GMD yang sama ada di beberapa arsip, mana yang dipakai.
5. Format tekstur PS4 (tiling, kode `0x2a`). Ini hanya untuk Fase 4.
6. Pesan sistem executable mana yang tampil di B4S.
7. Arti `VREQ`/`IDFC` untuk menebak pembicara (berguna untuk konteks batch). Tabel nama ada di `msg_name_jpn`
   (`START_DATE`, `START_TAKEDA`…).

---

## 2. Tooling per langkah

Alur: **ekstrak → terjemah → QA → bangun ulang → paket patch → pasang di HP → update**.

| Langkah | Yang dikerjakan | Sudah ada | Harus ditulis |
|---|---|---|---|
| 0. Inventaris | daftar arsip, GMD dan tekstur, ukuran | prototipe `arcscan.py`, `gmdscan.py`, `gmdcat.py`, `texjpn.py` (Lampiran A) | pindahkan ke `tools/patchindo/` (keputusan owner, karena ini kode) |
| 1. Ekstrak | GMD → TSV, satu baris per segmen unik | format terurai (1.2). Pola TSV Utage: `key status ja id count loc ctx note` (`UTG/tools/dump_text.py:3-16`) | `b4s_text.py dump`: kunci = hash teks Jepang tanpa `VREQ/IDFC/IDFO`; `loc` = `arsip#nama_gmd.indeks`; `ctx` = kode suara/wajah + pembicara; kolom tambahan `maxpx`, `maxlines`. Dump ulang mempertahankan terjemahan lewat kunci, lalu `loc` (seperti Utage) |
| 2. Batch | baris belum terjemah → `work/tl_id/in/*.tsv` | `UTG/tools/tl_chunks.py` (≥60 % batch, 3.500 karakter / 220 baris, potong di batas adegan; baris 3-6, 86-118) | salinan yang disesuaikan: kolom pembicara dari `VREQ`, batas adegan = `DRAMA_N` / indeks berurutan |
| 3. Terjemah | agy menulis `out/*.tsv` (`key, id, note`). Claude mengambil alih kalau kuota agy habis | alur dan aturan `UTG/docs/TL_AGENT.md`. Contoh pengambilalihan: `BS/stageD_report.md:5-10` | `docs/TL_AGENT_B4S.md`: aturan Utage + glosarium SB4 + daftar tag bagian 1.4 + batas px |
| 4. Impor | tolak baris kosong, tag beda atau glyph di luar font | `tl_chunks.py import` (baris 124-173) | glyph set = 3.961 kode dari GFD, tag dibandingkan sebagai multiset per segmen |
| 5. QA | `check.py`: kosong, sisa huruf Jepang, tag, glyph, **overflow 0**, hitung `ragu:` | `UTG/tools/check.py:29-102`, `wrap.py` | `check_b4s.py`: lebar per baris dengan advance GFD asli (bagian 1.8), jumlah baris ≤ batas kotak (tabel dari Fase 0), `Invalid Message` tidak berubah, `<NAME>`/`<COL>` lengkap, cek glosarium (fitur yang dijanjikan di Utage tapi tidak berjalan, `check.py:5,386-396`) |
| 6. Bangun ulang GMD | ganti blok string, perbarui `0x20` | — | `b4s_text.py build`: uji pulang-pergi wajib (parse → tulis tanpa perubahan = byte identik) |
| 7. Bangun ulang ARC (hanya di PC, untuk uji) | entri yang tidak berubah disalin mentah, GMD dikompres ulang | — | `arcpack.py`: tanpa padding, flag dipertahankan |
| 8. Paket patch | `B4STXT1` (bagian 2.1) | pola `SB3UPAT1` (`UT/u_make_patch.py:17-21`) | `make_b4s_patch.py`. Tidak memuat teks Jepang, label atau byte game |
| 9. Pasang di HP | baca sumber dari folder **atau** `.pkg`, cek SHA-256, bangun, tulis ke folder mod | pembaca `.pkg` Java (`B:pkg/PkgFileSystem.java:98-122`), pola menu RT mod (`B:AppFiles.java:610-649`), pola Utage (`UA:GamePatch.java:297-530`: `.part` + rename, penanda selesai ditulis terakhir, coba ulang, batas thread) | `TextPatch.java` + UI (bagian 2.3) |
| 10. Muat di game | overlay file | `BB_MODS_DIR`, satu folder (`runtime/pcport/runtime_file.c:202-214`, mode `.pkg` di 336-351, log `BB_MOD_TRACE` 578-586) | (a) beberapa folder mod; (b) overlay "sambung" ARC (bagian 2.2) |
| 11. Update patch | katalog JSON, unduh bisa dilanjutkan, cek SHA-256 | `UA:PatchCatalog.java:27-31,149-275`; HTTP GitHub B4S di `B:DriverManager.java:40,252-359` | `PatchCatalog` untuk B4S |
| 12. String executable | patch byte data | `make_patches.py` + loader `--patches` + `tools/bbprobe/check_patches.py` | opsi `--text-id <tsv>` (39 string). Cek panjang ≤ byte asli, atau pindah ke ruang kosong |
| 13. Tekstur (Fase 4) | decode/encode TEX 0x9d PS4, gambar ulang, VCDIFF | `Vcdiff.java` Utage (decoder RFC 3284 xdelta3 `-S none -A`, `UA:Vcdiff.java:7-12`), pipeline gambar Utage (`UTG/PLAN.md:188-203`) | RE format + tiling, `texedit` B4S |
| 14. Subtitle film (Fase 5) | file waktu milik sendiri, digambar oleh overlay B4S | overlay ImGui (`runtime/gpu/shim/bbport_overlay.cpp`), AvPlayer B4S tahu film dan jam putarnya | transkrip, format `.srt` sendiri, penggambar |

### 2.1 Format patch `B4STXT1` (usulan)

Polanya meniru Utage (`UA:GamePatch.java:48-57`), tetapi isinya teks, bukan delta biner.

**Header JSON:**

```text
"B4STXT1" u32 len JSON{format:1, game:"CUSA01159", app_ver:"01.02", id:"indo", name, version,
                       lang:"id", targets:N, exe_patch:bool, textures:M}
```

**Record per GMD** (zlib):
- daftar path arsip yang memuatnya (semua salinan);
- nama entri;
- SHA-256 dan ukuran GMD **asli** setelah dekompresi;
- jumlah string;
- daftar `(indeks, teks Indonesia UTF-8)` hanya untuk string yang berubah.

**Record lain:**
- opsional: patch byte executable (39 string), sebagai file `patches.bin` kecil;
- opsional (Fase 4): record tekstur `VCDIFF` + SHA-256 sumber/hasil.

**Penutup:** `"B4SEND1"` + jumlah record.

**Kenapa begini:**
- Tidak ada teks Jepang, label atau tabel hash game di dalamnya. Semua itu diambil dari file pemain.
- Ukurannya kecil. Dugaan: beberapa MB untuk Fase 1–3, dibanding 63–270 MB patch Utage (`BS/out/make_patch.log`).
- SHA-256 per GMD sumber memastikan pemain memakai data 01.02 resmi. Kalau pemain memakai update "Mod.English",
  `boot-linked.bin` tetap lolos (`launcher-pkg.md:104-105`), tetapi GMD yang diubah Indra (dugaan) akan ditolak
  dengan pesan "file sudah diubah patch lain".

### 2.2 Cara memuat di game: dua mode

| | Mode A: salin arsip utuh ke folder mod | Mode B: overlay "sambung" ARC (native) |
|---|---|---|
| Cara | HP membangun arsip baru lengkap: entri lain disalin mentah, GMD dikompres ulang. Ditulis ke `filesDir/patch/indo/nativePS4/...`, dibaca lewat `BB_MODS_DIR` yang sudah ada | HP hanya menulis file samping `X.arc.b4sx`: header ARC baru (jumlah entri sama, entri GMD menunjuk ke ekor) + GMD terkompres di ekor. Runtime melayani file virtual: `[header baru][sisa file asli][ekor]` |
| Perubahan native | tidak ada (atau hanya multi-folder) | `runtime/pcport/runtime_file.c`: `do_open` (479+) mencari file samping dan mengecek ukuran sumber; `do_read_untimed` dan `do_pread_untimed` (683-735) beserta `pkg_read` (670-682) memetakan rentang; `lseek`/`fstat`/`stat` memakai ukuran baru. Dugaan ±200 baris C + uji |
| Ruang di HP | Fase 1: 11 arsip UI ±375 MB. Fase 2: +40 arsip `plNNN.arc` ±98 MB. **Fase 3: +3.095 arsip panggung ±6,7 GB** (total 3.146 arsip, 7,1 GB; `arcsize.py`) | ±80 MB untuk semuanya (GMD terkompres asli total 79,5 MB; teks Latin 1 byte/huruf, Jepang 3 byte/huruf) |
| Waktu bangun di HP | harus membaca 7,1 GB untuk Fase 3 (dugaan: menit, ditambah dekripsi pkg) | hanya header + entri GMD (±80 MB terkompres). Dugaan < 1 menit |
| Risiko | ruang penuh, waktu lama | kode baru di jalur baca file, jadi perlu uji semua jalur (folder dan `.pkg`) |

**Saran:**
- Fase 0–2 bisa dengan Mode A, cepat dan tanpa native.
- Mode B dibangun sebelum Fase 3, lalu dipakai untuk semua.
- Untuk kedua mode, `BB_MODS_DIR` sebaiknya menerima beberapa folder berurutan. Sekarang satu folder dipakai menu RT
  (`B:GameActivity.java:195-198`). Rencana ini sudah ada di `fitur-tambahan-2026-12-08.md:468-471`.

### 2.3 Perubahan Java di B4S (usulan)

- **`TextPatch.java`**:
  - membaca `B4STXT1`;
  - membuka sumber lewat `GameSource` (folder) atau `PkgFileSystem` (mode `.pkg`);
  - mengecek SHA-256;
  - membangun dengan thread terbatas, `.part` + rename, dan penanda `patch.json` yang ditulis terakhir. Ini pola
    Utage (`UA:GamePatch.java:309-311,394-413,474-529`).
  - Dibangun ulang otomatis kalau sumber game berubah. Kaitnya di `GamePreparer`, seperti kait shader di
    `launcher-pkg.md:116`.
- **UI** di Pengaturan:
  - "Patch Bahasa: Tidak ada / Indonesia";
  - unduh/perbarui dari katalog;
  - Sheet progres;
  - ganti instan tanpa pasang ulang, karena tiap patch punya folder sendiri. Pola Utage: `UA:HomePage.java:364-366,389-395`.
- **`GameActivity`:** `BB_MODS_DIR` = daftar folder (menu RT + patch aktif). Patch executable dilapis di atas preset
  grafis (`AppFiles.installPatchFile`, `B:GameActivity.java:191`).
- **Katalog:** JSON seperti `patches.json` Utage (`id, name, version, url, size, sha256, updates[]`), di GitHub
  Releases milik owner. Patch kecil, jadi unduhan utuh per versi sudah cukup. Delta update (format 3 Utage) tidak
  diperlukan.

---

## 3. Fase, perkiraan usaha, dan uji terima

Perkiraan dalam hari kerja, kasar.
- Batch agy dihitung 3.500 karakter Jepang per batch, seperti Utage.
- Kecepatan agy diasumsikan setara Utage Stage D (98 batch battle, `BS/stageD_report.md`). Ini dugaan.

| Fase | Isi | Perkiraan | Prasyarat |
|---|---|---|---|
| **0. Alat dan uji pseudo-lokalisasi** | `b4s_text.py` (dump, build, uji pulang-pergi), `arcpack.py`, `check_b4s.py`, format `B4STXT1`, `TextPatch.java` Mode A, multi-folder `BB_MODS_DIR` | 5–7 hari | keputusan 1–3 |
| **1. Menu dan istilah UI** | 3.962 baris (106 rb karakter, ±31 batch) + 39 string executable + glosarium final | 4–5 hari (1 hari agy, sisanya QA dan uji) | Fase 0 |
| **2. Cerita/drama** | 2.744 baris drama (82 rb, ±24 batch) + profil galeri (`msg_gallery_character`, 74 baris) | 3–4 hari | Fase 1 (glosarium dan register karakter) |
| **3. Dialog battle dan sisanya** | 21.059 baris (602 rb, ±172 batch) + Mode B native | 8–10 hari (agy 2–4 hari paralel dengan Mode B 3–4 hari, lalu QA + uji) | Fase 2 |
| **4. Tekstur (opsional)** | RE format TEX PS4, lalu gambar ulang judul menu (`mode`, `title`, `setup`, `common`, `settei`, `system`, `pause`, `result`, `rulepanel`, `mission`: ±190 tekstur), lalu `manual` (30), `nenpyo_text` (194), dan seterusnya | 2–4 minggu. Utage menggambar ulang 816 tekstur / 2.139 label (`F:\Tekstur Utage Indonesia.pdf` hlm. 1) | keputusan 5 |
| **5. Subtitle film (riset)** | transkrip suara film/demo, `.srt` milik sendiri, penggambar overlay | belum bisa diperkirakan | keputusan 6 |

### Fase 0: alat dan uji pseudo-lokalisasi

**Uji di PC:**
1. **Pulang-pergi:** 3.089 GMD diparse lalu ditulis tanpa perubahan harus byte identik. Arsip yang dikemas ulang
   harus punya isi dekompresi yang identik per entri.
2. **Patch pseudo:** setiap string diganti teks ASCII yang menandai lokasinya dan dibuat 1,7× lebih panjang. Contoh:
   `[m001_00#53] Aaaa aaaa …`, dengan tag yang sama persis.

**Uji di Poco** (Mode A, hanya UI + drama + satu panggung):
- folder mod terbaca (`BB_MOD_TRACE=1`, `runtime_file.c:578-586`);
- teks pseudo tampil di semua layar yang dikunjungi;
- apakah ada pembungkusan otomatis, dan berapa baris yang muat per jenis kotak;
- tidak ada crash "font stack" setelah 30 menit;
- waktu loading tidak berubah.

**Hasil:**
- tabel `batas_kotak.tsv` (kategori/label → px maks, baris maks) untuk `check_b4s.py`;
- jawaban untuk poin 1–4 di bagian 1.12.

### Fase 1: menu dan istilah UI

**Isi:**
- semua GMD kategori UI;
- 39 pesan sistem;
- glosarium dan nama (`msg_name_jpn`, 291 baris) dikunci dulu, karena dipakai `<NAME>` di battle.

**Uji terima di Poco** (screenshot setiap layar; owner yang menentukan kapan HP boleh dipakai):
- layar judul → menu utama: teks bantuan di bawah layar berbahasa Indonesia;
- pilih karakter dan persiapan battle (`msg_battle_prepare`): tombol bantuan "Tentukan / Kembali", teks
  `<COL>` berwarna benar;
- pengaturan (`msg_config`), jeda, hasil menang/kalah, galeri, toko/hadiah (`msg_keihin_list`), daftar senjata
  (`msg_wep_name/info`) dan jurus (`msg_skill_list`, teks terpanjang 2.110 px);
- tidak ada teks terpotong atau keluar kotak, tidak ada kotak kosong, tidak ada sisa huruf Jepang selain dari
  tekstur;
- "Patch Bahasa: Tidak ada" mengembalikan teks Jepang;
- sesi 30 menit tanpa crash; `game.log` bersih.

### Fase 2: cerita/drama

**Isi:** 40 file drama dan profil galeri. Register per karakter mengikuti tabel bagian 4.3.

**Uji terima di Poco:**
- mulai 戦国創世 dengan Date Masamune: semua drama sebelum dan sesudah pertempuran pertama tampil berbahasa Indonesia,
  potret wajah tetap benar (`IDFC`), suara tetap jalan (`VREQ`);
- sampel 5 karakter lain (Yukimura, Ishida, Ieyasu, Yoshiteru, Rikyu), sampai drama kedua;
- tidak ada overflow (maksimal baris sesuai `batas_kotak.tsv`);
- galeri profil karakter tampil utuh.

### Fase 3: dialog battle dan sisanya

**Isi:** semua `msg_mNNN_*` (Mode B) dan sisa UI yang terlewat.

**Uji terima di Poco:**
- satu panggung lengkap (Osaka Free Battle dan satu panggung cerita): subtitle dialog bertempur, laporan
  "50 dikalahkan!", "Markas <nama> direbut!", tujuan misi, laporan musuh dicari (`おたずねもの`);
- uji co-op 2P: teks `<COL FF6666FF>２P</COL>`;
- ruang dipakai ≤ 100 MB (Mode B), waktu bangun di HP dicatat;
- mode folder **dan** mode `.pkg` sama-sama lolos;
- sesi 60 menit di battle tanpa crash, fps sama dengan tanpa patch (overlay tidak menambah biaya baca yang terasa).

### Fase 4 (opsional): tekstur

**Uji terima:**
- judul mode di menu utama, halaman manual dan papan misi tampil berbahasa Indonesia;
- RAM tidak naik berarti di Mali (`fitur-tambahan-2026-12-08.md:482`).

### Fase 5 (riset): subtitle film

- Tentukan dulu apakah transkrip suara boleh dan layak dibuat. Sumber teks Jepang tidak ada di data, jadi harus
  ditranskrip dari audio milik owner (manual atau ASR).
- Subtitle digambar overlay B4S, sehingga file film tidak diubah dan tidak dikirim.

---

## 4. Draf panduan gaya (selaras dengan Indonesia Utage)

### 4.1 Aturan umum (diambil dari Utage)

**Nama:**
- Hepburn sederhana **tanpa makron**, urutan Jepang: Date Masamune, Katakura Kojuro, Oshu
  (`UTG/docs/GLOSSARY.md:3-5`).
- Pakai ejaan yang sama dengan Utage untuk karakter yang sama.

**Ejaan:** EYD/KBBI. Kalimat bahasa Inggris Masamune tetap bahasa Inggris (`UTG/docs/STYLE.md:29-34`).

**Honorifik dipertahankan:** -dono, -sama, -kun, -chan, Aniki, Taisho (Sasuke → Yukimura), Danna, Oyakata-sama
(`STYLE.md:39-40`, `TL_AGENT.md:31-32`).

**Nama jurus, senjata unik, item dan sumber daya dalam romaji** bergaya judul, misalnya `Uesugi no Shio`.
Deskripsinya dalam bahasa Indonesia (`STYLE.md:43-48`, `TL_AGENT.md:33-36`).

**Panjang:** terjemahkan maknanya, singkat, sasaran ≤ ±1,7× jumlah huruf Jepang (`TL_AGENT.md:16-17`). Batas px
dari `check_b4s.py` lebih menentukan.

**Register:**
- aku/kau untuk tokoh kasar dan yang setara;
- saya/Anda untuk bawahan dan tokoh sopan;
- hamba/engkau untuk tokoh kuno (`STYLE.md:41-42`, tabel per karakter `:56-88`);
- penutur santai memakai nggak/kok/sih, sedangkan tak/takkan hanya untuk tokoh kuno (`:106-107`);
- idiom diterjemahkan menurut makna;
- tujuan misi diawali kata kerja (`:111-122`).

**Seruan tempur:** bentuk wajar seperti `Hiaaat!` (`STYLE.md:52-53`).

**Keputusan owner di Utage yang ikut berlaku:**
- 布教 = `khotbah`;
- `dearuka` Nobunaga dipertahankan;
- 大将 sebagai jabatan = `panglima` (`STYLE.md:95-96`).

**Catatan `ragu: <alasan>`** untuk baris yang meragukan. Diselesaikan di putaran review (`BS/stageE_report.md:13`).

**Tag:** semua tag bagian 1.4 utuh, dengan multiset yang sama per segmen. `Invalid Message` tidak disentuh.

**Font:** semua ASCII boleh dipakai, karena di B4S `# & [ ]` tersedia. Hindari huruf beraksen. Pakai `…` dari
font.

### 4.2 Glosarium (draf)

Kolom "Frek." = jumlah baris TM yang memuat istilah (`termfreq.py`). Istilah yang sudah ada di Utage mengikuti Utage.

| JP | Usulan ID | Frek. | Sumber/catatan |
|---|---|---|---|
| 戦国創世 (nama mode) | **Sengoku Sosei** (judul mode, romaji) + penjelasan "mode cerita" di teks bantuan | 4 | keputusan owner. Konsisten dengan aturan romaji untuk nama khas |
| 天下創世 (の詔) | **Tenka Sosei** / "titah Tenka Sosei" | 18 / 13 | konsep cerita SB4. Pilihan lain: "Penciptaan Ulang Negeri" |
| 創世年表 | Kronik Sosei | 2 | |
| 天政奉還 | Tensei Hokan (plesetan 大政奉還) | 7 | `ragu:` sampai owner memutuskan |
| 自由合戦 | Pertempuran Bebas | 2 | Utage `GLOSSARY.md:124` |
| 天下統一 | Penyatuan Negeri | 17 | Utage `:121` |
| 天下 / 天下人 / 天下一 | negeri / Penguasa Negeri / Terbaik di Negeri | 205 | Utage `text/tenka.tsv:317,371` |
| 合戦 | pertempuran | | Utage `:137` |
| 武将 | panglima | 216 | Utage `:138` |
| 総大将 | panglima tertinggi | 28 | Utage `:139` |
| 大将 | panglima (jabatan), Taisho (sapaan) | 329 | Utage `STYLE.md:95-96` |
| 本陣 | markas utama | 32 | Utage `:143` |
| 陣地 / 陣地占領 | markas / Markas direbut | 30 | sejalan dengan 拠点 = pos (Utage `:144`) |
| 撃破 / ５０人撃破！ | dikalahkan / "50 dikalahkan!" | 600 | Utage `:146` |
| 足軽 | serdadu | 94 | Utage `:185` |
| X軍 / X軍武将 / X軍兵士 | Pasukan X / Panglima X / Prajurit X | 893 (軍) | Utage `:194,259-260` |
| 筆頭 | Bos | 78 | Utage `:152` |
| 独眼竜 / 甲斐の虎 / 第六天魔王 | Naga Bermata Satu / Harimau Kai / Raja Iblis Langit Keenam | 42 / 39 / (魔王 179) | Utage `:195` |
| 将軍 | Shogun | 146 | Yoshiteru. Huruf besar sebagai gelar |
| 帝 | Kaisar | 168 | |
| 日ノ本 | Hinomoto (puitis) / Jepang | 124 | `ragu:` per konteks |
| BASARA / バサラ技 / バサラゲージ | BASARA / Jurus BASARA / Gauge BASARA | 269 / 18 / (ゲージ 33) | Utage: BASARA技 = Jurus BASARA (`:134`) |
| 粋の至り / 粋ゲージ | **Iki no Itari** / Gauge Iki | 15 / 15 | mekanik khas SB4, romaji |
| 戦極ドライブ (Sengoku Drive) | Sengoku Drive | **0 di teks GMD** | Utage `:136`. Di SB4 tidak muncul di teks (mungkin di tekstur/manual). Simpan untuk Fase 4 |
| 固有技 / 固有奥義 | Jurus Khas / Jurus Rahasia | 144 / 54 | Utage `:135,160` |
| 銘 | Mei (ukiran senjata) | 325 | romaji, karena item khas. Deskripsi menjelaskan |
| 遊戯書 / 合戦遊戯書 | Kitab Yugi / Kitab Aturan Tempur | 29 / 3 | `ragu:` (romaji atau terjemah) |
| おたずねもの / おたずねものビンゴ帳 | Buronan / Buku Bingo Buronan | 45 / 4 | |
| 戦友 | Rekan Tempur | 26 | |
| 景品 / 景品交換 | Hadiah / Tukar Hadiah | 94 | |
| 衣装 (其の壱…) | Kostum (I, II, III…) | 420 | 其の壱 = "ke-1" atau angka Romawi, keputusan owner |
| 印籠 / 砥石 / 玉鋼 / 小判 | Inro / Batu Asah / Tamahagane / koban | 21 / 24 / 22 / 26 | romaji untuk item khas, seperti aturan Utage. 両/小判/石 = ryo/koban/koku (Utage `:170`) |
| 合成 / 解体 | Gabungkan / Bongkar (senjata) | 16 / 15 | |
| 道場 | Dojo | 82 | |
| 難易度 / 究極 | Tingkat Kesulitan / Ultimate (atau Puncak) | 3 / 10 | sesuaikan dengan tekstur menu |
| ドラマルート / アニメルート | Rute Drama / Rute Anime | 75 / 19 | |
| 兵糧 | perbekalan | 17 | |
| ネットバサラ屋 | Net Basara-ya | 7 | layanan daring, romaji |
| 様 / 殿 | -sama / -dono (dipertahankan) | 3.019 / 515 | aturan honorifik |

### 4.3 Daftar karakter yang perlu register (baru dibanding Utage)

Utage sudah punya tabel register untuk tokoh lama (`STYLE.md:56-88`). SB4 menambah tokoh yang belum ada di sana.
Daftar ini dari label `START_*` di `msg_name_jpn` dan tema BGM. Perlu tabel register baru, ditetapkan di Fase 1
sebelum drama:
- Ashikaga Yoshiteru, Sen no Rikyu, Kyogoku Maria, Shima Sakon, Goto Matabei, Amago Haruhisa, Ii Naotora,
  Tachibana Muneshige, Otomo Sorin, Mogami Yoshiaki, Matsunaga Hisahide, Kuroda Kanbei, Tsuruhime, Kobayakawa
  Hideaki, Tenkai, Shibata Katsuie, dan lainnya (semua nama ini muncul di teks drama/misi; daftar lengkap diambil
  dari `msg_name_jpn` di Fase 1).
- Ejaan memakai Hepburn tanpa makron. Nama yang sudah ada di `UTG/docs/names_army.tsv` mengikuti file itu.

---

## 5. Risiko, batas hukum, dan keputusan owner

### 5.1 Batas hukum (wajib)

- **Jangan pernah mengirim, meng-host atau menautkan file game.** Termasuk `.arc`, GMD (walau "hanya teks"), font
  GFD, tekstur, film, `eboot`, atau arsip hasil bangun ulang.
  - Patch hanya berisi teks Indonesia buatan tim + nomor string + hash.
  - Delta tekstur (Fase 4) hanya dibuat dari gambar ulang buatan tim, seperti Utage (`UT/u_make_patch.py:14-15`,
    README U3 `:17,88`).
- **Jangan memakai patch pihak ketiga:** tidak sebagai file, tidak sebagai sumber terjemahan, dan tidak ditautkan.
  Ini termasuk patch Indra, PKG "Mod.English" di `F:\`, dan patch PS3 MrGredy (`fitur-tambahan-2026-12-08.md:477-479`).
  - Membaca daftar file PKG itu (bagian 1.9) hanya boleh untuk riset tata letak, kalau owner setuju. Isinya tidak
    diekstrak atau dipakai.
- **Teks sumber Jepang tidak masuk ke repo publik.**
  - Remote B4S adalah `https://github.com/PotatoRecomp/B4S-Android.git` (`git remote -v`).
  - Kerja terjemahan (TSV berisi kolom `ja`) diletakkan di repo/folder privat seperti `F:\utage`. Data game di
    sana tercantum di `.gitignore` (`UTG/.gitignore:1-12`).
- Logo dan merek Capcom pada tekstur (misalnya judul `戦国BASARA4 皇`) tidak digambar ulang. Patch tidak memakai logo
  Capcom.
- **Lisensi:**
  - kode B4S GPL-2.0-or-later (`runtime/b4s/pkgfs.h:1`, `NOTICE.md:15-19`), jadi kode Kuriimu2 (GPL-3.0) tidak
    disalin;
  - lisensi teks terjemahan diputuskan owner.

### 5.2 Risiko teknis

| Risiko | Dampak | Penangkal |
|---|---|---|
| Kotak teks tidak muat teks Indonesia (±1,23× lebar, ditambah baris) | teks terpotong | Fase 0 mengukur batas. `check_b4s.py` overflow 0. `<SIZE>` hanya setelah diuji |
| Crash font stack pada teks panjang atau banyak tag (bagian 1.4) | game tertutup | patch canary sudah default. Uji 30–60 menit per fase. Tag tidak boleh bertambah |
| GMD ganda di beberapa arsip | sebagian teks tetap Jepang | tambal semua salinan (record menyimpan semua path) |
| Ruang HP (Mode A di Fase 3 = 7,1 GB) | patch gagal dipasang | Mode B sebelum Fase 3 |
| Jalur baca baru (Mode B) | file rusak terbaca, game hang | uji di PC dengan `pkgfs_test.c` (pola yang sudah ada) dan folder; cek ukuran sumber; matikan otomatis kalau tidak cocok |
| Pemain memakai data yang sudah dimodifikasi ("Mod.English") | hasil campur | SHA-256 per GMD sumber, menolak dengan pesan jelas |
| Kuota agy habis | jadwal mundur | Claude melanjutkan batch yang sama dengan aturan yang sama (`BS/stageD_report.md:5-10`). Jangan jalankan dua agy di folder `out/` yang sama |
| Kualitas terjemahan mesin (register, istilah) | teks terasa kaku | glosarium dikunci di Fase 1. Kolom pembicara dari `VREQ`. Putaran review seperti Utage (281 temuan, `UTG` commit `2408f98`) |
| Judul menu tetap Jepang (tekstur) | menu terasa setengah | Fase 4, atau halaman "Panduan menu" di launcher (`fitur-tambahan-2026-12-08.md:361-382`) |
| Subtitle film tidak ada | cutscene tanpa teks | Fase 5. Komunikasikan ke pemain sejak rilis pertama |

### 5.3 Keputusan owner

1. **Cakupan rilis pertama:** UI + drama saja (Fase 1–2, bisa dengan Mode A tanpa native), atau langsung sampai
   battle (Fase 3, butuh Mode B)?
2. **Mode pengiriman:** setuju Mode B (overlay sambung di `runtime_file.c`) + `BB_MODS_DIR` multi-folder?
3. **Tempat kerja terjemahan:** repo privat baru (misalnya `F:\b4s-indo`, pola `F:\utage`), dan alat
   `tools/patchindo/` di repo B4S tanpa teks game?
4. **Hosting patch:** GitHub Releases akun owner (seperti `DeZer04/sb3utage-indo`, `UA:PatchCatalog.java:32`)?
   Nama id `indo`?
5. **Tekstur (Fase 4):** gambar ulang judul menu dan manual, pakai cara Utage (kaligrafi buatan generator + teks
   font)? Atau biarkan Jepang plus panduan menu di launcher?
6. **Subtitle film (Fase 5):** lanjut riset transkrip suara milik sendiri + overlay, atau ditunda?
7. **Istilah kunci:**
   - 戦国創世 / 天下創世: romaji atau diterjemahkan?
   - 其の壱: angka Romawi atau "ke-1"?
   - 銘 / 遊戯書: romaji atau diterjemahkan?
   - 天政奉還: bagaimana menjaga plesetannya?
8. **Bahasa Inggris** setelah Indonesia (seperti Utage `full-en`)? Kalau ya, kolom `en` disiapkan sejak Fase 0.
9. **Penyebutan agy/Claude:** dokumen ini menyebutnya karena diminta. Aturan "tanpa atribusi AI" berlaku untuk
   commit dan dokumen publik, jadi bagian alur kerja perlu disunting kalau `docs/research` dipublikasikan.
10. **Daftar file PKG "Mod.English":** boleh dibaca untuk riset tata letak (bagian 1.9), atau tidak disentuh sama
    sekali?

---

## Lampiran A: skrip dan hasil (scratch, sementara)

Folder: `C:\Users\DESAIN~1\AppData\Local\Temp\claude\F--\76c7fda0-65eb-43b3-b472-165e487b6bec\scratchpad\patchindo\`.
Semua skrip baca-saja dan membuka data di memori. Folder ini bisa hilang setelah sesi selesai. Di Fase 0, skrip
akan ditulis ulang di `tools/patchindo/` setelah owner setuju.

| Skrip | Isi | Hasil utama |
|---|---|---|
| `arcscan.py` | header semua ARC, tipe entri, magic | 6.324 arsip, 203.531 entri, 0 rusak. GMD `0x242BB29A`: 3.215 entri |
| `arcpeek.py` | hexdump satu entri (dekompresi di memori) | layout GMD/GFD/TEX/XFS |
| `gmdscan.py` | parse semua GMD, tag, ukuran | 3.089 unik, 0 meleset ukuran, daftar tag |
| `gmdcat.py`, `tmcount.py`, `tmcount2.py` | kategori, baris unik, karakter | tabel bagian 1.3 |
| `gmdlabels.py`, `gmdgrep.py`, `termfreq.py` | label, cari istilah | glosarium bagian 4.2 |
| `jpscan.py`, `sdlstr.py` | teks Jepang di luar GMD, isi scheduler demo | hanya komentar pengembang. Demo tanpa trek pesan |
| `texjpn.py`, `texhdr.py` | tekstur `jpn` | 3.593 unik, 1,97 GB, TEX `0x9d` |
| `gfd.py`, `gfd2.py`, `linestat.py` | font dan lebar baris | ASCII lengkap, advance, px per kategori |
| `arcsize.py` | ukuran arsip yang memuat GMD | 3.146 arsip, 7,1 GB. GMD terkompres 79,5 MB |

**Contoh baris TSV usulan** (kolom seperti Utage, ditambah batas):

```text
key        status  ja                                   id                                         count  loc                    ctx            maxpx  maxlines  note
5f1c…      draft   俺が兵法を学んだのは…今、この時の為か…！  Aku belajar strategi perang… demi saat ini! 1      m001_00#53             VREQ 2023/23   1300   3         tl-agen
```
