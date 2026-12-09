# Edisi Lite B4S: HUD minimal, APK terpisah, paket game kecil (riset 2026-12-09)

**Permintaan owner.** Edisi "lite" untuk HP lemah:

1. Saat battle hanya **HUD pemain** (potret, nyawa, gauge Basara/spesial, penghitung kill/combo) dan **minimap**
   yang tampil. Kotak dialog berpotret, notifikasi, nama dan bar HP di atas kepala musuh disembunyikan.
2. **APK terpisah** yang bisa dipasang di samping APK biasa.
3. **Paket game yang diperkecil** ("file pkg yang sudah di-reduce"), supaya unduhan dan ruang simpan jauh lebih
   kecil dari 29,9 GB.

**Cara kerja dokumen ini:**

- Riset dan rencana saja. Tidak ada kode yang dikirim. Ada satu prototipe buangan (generator file patch) di folder
  scratch, untuk membuktikan bahwa file patch-nya sah (bagian A6).
- Data game dibaca di `F:\PS4\CUSA01159\uroot` (v1.02 gabungan), baca-saja. Tidak ada data game di repo atau di
  dokumen ini, selain nama pendek (nama kelas, nama file, nama node).
- Tanpa HP, tanpa adb. Log HP lama (`build/phone-logs/`) dan zip tester (`F:\log sumeragi\tester\`) hanya dibaca.
- Bagian B (APK) dan C (paket kecil) dikerjakan oleh dua sub-agen riset dan dicek ulang di beberapa titik.

**Status tiap klaim:**

| Kata | Arti |
|---|---|
| **Terverifikasi** | Dibaca di image eboot v1.02 (disassembly capstone), di data game, atau di kode repo |
| **Diukur** | Angka dari log HP |
| **Dugaan** | Masuk akal dari kode, tapi belum dibuktikan di HP |
| **Perkiraan** | Hitungan kasar |

**Istilah:**

- **Unit GUI**: satu objek layar game (kelas `uGUI…`, misalnya `uGUIHud`). Tiap unit memuat satu file tata letak
  `.gui` dan menggambarnya tiap frame.
- **Instance**: satu simpul (node) di pohon tata letak `.gui`, misalnya `SerihuM` (kotak dialog). Tiap instance punya
  bit `Visible`.
- **Vtable**: tabel alamat fungsi milik satu kelas. Slot `+0x60` = fungsi gambar (draw) unit.
- **Cave**: potongan kode baru di area nol eboot, seperti cave cheat (`docs/research/cheats.md`).
- **FEX**: emulator x86-64 untuk kode yang tidak ada di `librecomp.so`.

---

## Ringkasan

**Rekomendasi:**

1. **HUD minimal = file patch baru `patches-litehud.bin`** (lapisan seperti cheat). Isinya:
   - slot draw di vtable beberapa unit GUI diarahkan ke cave kecil;
   - cave membaca satu byte flag.
   - **Semua fungsi game tetap utuh.** Jadi modul recomp tidak perlu dibangun ulang. Prototipe lolos
     `check_patches.py --module` dengan modul 1.0: "0 functions native" (A6).
2. **Presisinya tinggi**, karena mesin GUI sudah punya "sembunyikan per simpul":
   - kotak dialog, laporan battle dan pesan "tercapai" ada di **file yang sama** dengan HUD pemain (`hud00`);
   - tapi mereka di **satu cabang sendiri**, `n_CenterCenter` (instance 37);
   - cave mematikan bit `Visible` cabang itu **hanya selama unit digambar**, lalu menyalakannya lagi;
   - logika game, animasi, suara dan timer tidak melihat perubahan apa pun (A5).
3. **Bisa jadi switch di app dan di menu ≡ dalam game**, seperti cheat. Byte flag diubah langsung, tanpa restart.
4. **APK Lite:** product flavor `lite` (`applicationIdSuffix ".lite"`), folder data `/sdcard/B4S-Lite`, nama aset
   rilis `b4slite-*.apk` (bagian B).
5. **Paket kecil:** jangan menghapus `.arc`. Urutannya:
   - ganti film dengan stub;
   - lalu dedup arsip (lossless);
   - lalu (opsional) buang mip teratas tekstur.
   - Hasilnya ±22 GB → ±10 GB → ±7,7 GB (bagian C).
   - Dibangun oleh **alat reduce dari dump milik pemain sendiri**. Kita tidak pernah mengirim data game.

**Perkiraan usaha:**

| Bagian | Hari kerja | Catatan |
|---|---|---|
| A. HUD minimal (generator, loader, menu, setelan, uji) | 2,5-3,5 | + ½-1 hari uji HP |
| B. APK Lite terpisah | 2-3 | termasuk uji pasang berdampingan |
| C1. Stub film + terima paket/folder kecil + alat reduce PC (film) | 4-6 | ±22 GB |
| C2. Dedup arsip (berkas virtual, kode dibagi dengan Mode B patch Indo) | 3-5 | ±10 GB |
| C3. Buang mip teratas tekstur | 2-3 + 1-2 uji HP | ±7,7 GB |
| C4. Reducer di HP (Java) | 3-5 | opsional |

**Performa HUD minimal (jujur):** kecil. Perkiraannya:

- 20-50 draw lebih sedikit per frame saat ramai;
- Poco X6: −0,3 sampai −0,8 ms di thread GPU;
- Helio G99: −0,7 sampai −2,5 ms.

Itu 1-3 % frame di X6, dan paling banyak ±5-7 % kerja thread GPU di G99 saat banyak nama musuh tampil. **Nilai
utamanya layar yang bersih**, bukan fps (A7). Penghematan besar edisi Lite datang dari preset rendah, bukan dari HUD.

---

## Bagian A: HUD minimal saat battle

### A1. Cara GUI MT Framework bekerja di game ini (terverifikasi)

**Unit dan file.**

- Tiap elemen layar adalah unit `uGUI…`, turunan `uBasaraGUI` (vtable `0x12f0e80`) dan `uGUI`.
- Unit memuat file `rGUI` (`.gui`, hash tipe arsip `0x22948394`) dari `.arc`:
  - `0x1d7ea0` memuat file;
  - vtable `+0xc8` = `0xaeb6b0` membangun instance.
- Eboot menyimpan pasangan nama kelas dan path file berdampingan (misalnya `uGUIHud` dan `ui\gui\hud\hud00`).

**Tabel instance** (dari pembangun `0xaeb6b0`):

| Lokasi | Isi |
|---|---|
| header file `+0x44` | jumlah instance |
| header file `+0xd8` | offset tabel record, 0x38 byte per record |
| record | id, saudara berikut, anak pertama, kelas, offset nama di tabel string (`+0x168`) |
| `[unit+0x108]` | instance akar |
| `[unit+0x110]` | array pointer instance, **diindeks nomor urut record** |
| header `+0x24` | anak pertama akar |

Bukti indeks: kode `uGUIHud` sendiri membaca `[+0x110]+0xe8` (indeks 29) dan `+0xf0` (indeks 30). Di file `hud00`,
indeks 29 = `n_LeftBottom` dan 30 = `n_RightBottom`. Kode memeriksa `Visible` simpul kiri-bawah dan mengatur jangkar
simpul kanan-bawah. Itu cocok dengan nama keduanya.

**Bit instance** (`cGUIInstance`, dword `+0x54`):

| Bit | Nama | Bukti |
|---|---|---|
| 0 | `Visible` | getter `0xff9460`, setter `0xc251c0`. Setter memanggil "stop" `0xc25880` saat dimatikan |
| 1 | `Play` | `0xff9470` / `0xff9480` |
| 3 | aktif | `0xc24c40`, bersama byte `+0x90` |

**Dua penelusuran pohon:**

- **Gambar** (`0xc25380`, dari `uGUI` draw `0xaea650` → `0xaeaa70`):
  - instance digambar hanya bila `(+0x54 & 9) == 9` (Visible dan aktif) dan byte `+0x90` = 0;
  - kalau tidak, seluruh anaknya juga dilewati.
- **Update** (`0xc252b0`):
  - memakai bit 1 dan 3 serta byte `+0x90`;
  - **bit `Visible` tidak dibaca.**
  - Jadi instance yang tidak terlihat tetap jalan animasinya.

**Gambar unit:**

- Slot vtable `+0x60` `uBasaraGUI` = `0x1d77f0`. Fungsi ini menggambar hanya bila byte unit `+0x2cd` atau `+0x2ce`
  menyala, lalu lompat ke `0xaea650`.
- Game sendiri punya sakelar "HUD tampil/tidak": `0x22a20` (manajer `sBasaraGUI`, vtable `0x12e7a70`) menulis
  `+0x2cd` di semua unit HUD. Siapa yang memanggilnya belum dicari.

### A2. Inventaris GUI battle

File-file ini ada di `ui\game.arc` (9,4 MB), kecuali bila disebut lain. Kolom "Draw" = isi slot `+0x60`. Keputusan
mengikuti permintaan owner. "Opsional" = owner memilih.

| Di layar | Kelas (vtable) | File `.gui` | Draw | Isi (nama simpul) | Keputusan |
|---|---|---|---|---|---|
| Potret, nyawa, Basara, voltase, rekan (kiri-bawah) | `uGUIHud` (`0x135b3b0`) | `hud00` | `0x1d77f0` | `[29] n_LeftBottom`: `PlFace`, `PlLifeG`, `PlBasaraG`, `n_VolGauge`, `n_TagGauge`... | **Tetap** |
| Penghitung kill "N斬", koban, pengali (kanan-bawah) | (sama) | `hud00` | | `[30] n_RightBottom`: `n_KillCounter`, `n_KobanCounter`, `n_Bairitu` | **Tetap** |
| **Kotak dialog berpotret**, laporan battle, pesan "tercapai" | (sama) | `hud00` | | `[37] n_CenterCenter`: `SerihuM` (台詞, potret `cp_face_msg`), `SenkyoM` (戦況), `TasseiM` (達成), plus versi `2P_` | **Sembunyikan** |
| Bar HP jenderal (kiri-atas, nama + HP) | (sama) | `hud00` | | `[17] n_EmGauge`: `EmLifeG`, `EmName`, `EmBasaraG`... | **Opsional** (bawaan: sembunyikan) |
| Gimik mode tertentu | (sama) | `hud00` | | `[41] n_LeftTop` (`OtokoSet`), `[84] n_LeftTop00` (`Seal`, `Chyouhan`) | Tetap |
| **Nama + HP di atas kepala** (musuh, juga sekutu) | `uGUILifeGauge` (`0x135c6d0`) | `embar` | `0x47bba0` (khusus) | `Gauge00`, `Name00`, `Icon00`, `ChemiGauge00`, `Help`, `1P2P` | **Sembunyikan** (seluruh unit) |
| Notifikasi item/jurus didapat | `uGUIPlInfo` (`0x1362330`) | `plinfo` | `0x1d77f0` | `PlinfpS00..05`, `PlinfpL`, `PlinfpM00..02` | **Sembunyikan** (seluruh unit) |
| Naik level, jurus baru, parameter naik, item, uang | `uGUIGuide` (`0x135aae0`) | `hud01` | `0x1d77f0` | `[3] Item`, `[5] LevelUp`, `[6] a_Arts`, `[9-12] ParaUp00-03`, `[14] MoneyPlus`, `[15] MoneyPlus2` | **Sembunyikan** (per simpul) |
| Prompt tombol, kuda, adu pedang | (sama) | `hud01` | | `[1] Button`, `[0] Uma`, `[2] Nagure`, `[7-8] Kengeki00-01` | **Tetap** (gameplay) |
| Lain di `hud01` (arti belum pasti) | (sama) | `hud01` | | `Special`, `Iroha`, `Otazunemono`, `Seibai00-02`, `LeveGacha`, `CoinCounterSet`, `RouletteTime` | Tetap dulu |
| Banner "gerbang terbuka" | `uGUIGate` (`0x135a8d0`) | `gate` | `0x1d77f0` | `OpenGate` | **Sembunyikan** |
| Minimap | `uGUINaviMap` (`0x1361950`) | `map\stNNN` + `map_common` (di arsip panggung) | `0x4be2f0` | | **Tetap** |
| Ikon minimap | `uGUINaviIcon` (`0x1361740`) | `icon` | `0x4a8880` | `RightTop`... | **Tetap** |
| Combo "HIT" (dugaan dari nama) | `uGUIHit` (`0x135af60`), `uGUIHitBG` (`0x135b1a0`) | `hits00`, `hits01` | `0x1d77f0` | `n_LCenter`, `n_Rotation` | **Tetap** |
| Panel misi (dengan tombol 了解) | `uGUIMissionPanel` (`0x135cf80`) | `mission` | `0x1d77f0` | `n_Mission`, `n_Message`, `m_Ryoukai` | **Tetap** (dugaan: menunggu tombol) |
| Panel sistem/tutorial (halaman, 了解) | `uGUIGuidePanel` (`0x135ad50`) | `system` (`game_common.arc`) | `0x1d77f0` | `n_System`, `n_Page`, `n_Ryoukai` | **Tetap** (menunggu tombol) |
| Prompt aksi, meriam, Iki, Issen, aturan, roulette, gauge misi | `uGUIButton`, `uGUICannon`/`CannonGauge`, `uGUIIkinoItari`, `uGUIFlashKiru`, `uGUIHudRule`, `uGUIRoulette`, `uGUIMultiGauge0xx` | `act_button`, `target`, `iki`, `Issen`, `setrule`, `roulette00`, `multi0xx` | campur | | **Tetap** (gameplay / tujuan) |
| Drama cerita (di luar battle) | `uGUIIDDramaBig/Face/Small` | `idrama00/01`, `result\idrama02` | | | Bukan HUD battle |

**Cara mendapat tabel ini:**

- Kelas → DTI → konstruktor → vtable: dari string nama kelas di eboot (skrip scratch `classes.py`).
- Isi file: 21 file `.gui` diekstrak ke folder scratch dan pohon instance-nya dibaca (`guidump.py`).
- "Arti" dari nama simpul:
  - `Serihu` = 台詞;
  - `Senkyo` = 戦況;
  - `Tassei` = 達成;
  - `Kengeki` = 剣戟;
  - `Nagaosi` = 長押し.
- Arti kanji itu dugaan dari nama, tapi cocok dengan teksturnya (potret `cp_face_msg` di `SerihuM`).

**Catatan penting:**

- **Tidak ada teks damage melayang** di data HUD battle.
- **Nama di atas kepala ditampilkan oleh satu unit untuk semua karakter.** Menyembunyikannya juga
  menyembunyikan **bar HP sekutu**. Itu berguna di misi kawal. Karena itu, nama musuh dibuat sub-pilihan sendiri.

### A3. Cara menyembunyikan, dibandingkan

| Cara | Presisi (HUD pemain + peta tetap, sisanya hilang) | Usaha | Risiko | Switch live di menu ≡ | Catatan |
|---|---|---|---|---|---|
| **(a) Patch slot draw + cave per instance** (disarankan) | **Tinggi.** Per simpul di dalam `hud00`/`hud01`, per unit untuk lainnya | 2,5-3,5 hari | Rendah. Tidak ada fungsi game yang diubah. Cave kecil jalan di FEX (±1 µs per unit per frame) | **Ya** (byte flag, seperti cheat) | Lolos `check_patches.py --module` tanpa membangun ulang modul (A6) |
| (a') Slot draw → draw kosong cUnit (`0xf17d10`), statis | Rendah. Hanya per unit. Tidak bisa memisah dialog dari HUD pemain (sama-sama di `hud00`) | 0,5 hari | Sangat rendah | Tidak (harus restart) | Cocok hanya untuk `uGUILifeGauge`, `uGUIPlInfo`, `uGUIGate` |
| (b) Overlay `.gui` hasil edit via `BB_MODS_DIR`, dibangun di HP dari `ui\game.arc` milik pemain | Tinggi (set `Visible` = 0 di data `n_CenterCenter`) | 3-4 hari: format parameter awal `.gui` belum diurai, arsip 9,4 MB dibangun ulang, `BB_MODS_DIR` harus bisa banyak folder | Sedang. Kode game bisa menyalakan `Visible` lagi (belum dicek). Setter `Visible` memanggil "stop" | Tidak (arsip dimuat ulang paling cepat di battle berikutnya) | Tanpa kode native, tapi kalah di semua kolom lain |
| (c) Renderer melewati draw UI (shader/tekstur) | **Rendah.** Semua sprite GUI memakai VS yang sama (`3cd93830`, juga untuk HUD pemain dan peta). Bingkai dialog berbagi atlas `hud_0xx` dengan HUD pemain. Renderer hanya melihat alamat GPU, bukan nama tekstur | 3+ hari | Tinggi: salah sembunyi, beda per HP | Ya | **Tidak disarankan** |
| (d) Sakelar HUD bawaan game (`0x22a20`, byte `+0x2cd`) | Tidak cocok: menyembunyikan **semua** HUD | 1 hari (cari pemanggil) | Rendah | Ya | Bonus "Sembunyikan semua HUD" untuk tangkapan layar, kalau owner mau |
| (e) Hentikan *update* unit yang disembunyikan | - | - | **Tinggi**: logika dialog dan antrian pesan bisa macet | - | **Jangan** |

### A4. Desain yang disarankan: `patches-litehud.bin`

**Byte flag `LITE`.**

- Letaknya `0x153df08`. Itu halaman yang sama dengan flag cheat (`0x153df00..02`), setelah akhir segmen data (`0x153de50`).
- Game tidak pernah menyentuhnya.

| Bit | Nama env | Yang disembunyikan |
|---|---|---|
| 0 | `dialog` | `hud00 [37] n_CenterCenter`: kotak dialog, laporan battle, "tercapai" (1P dan 2P) |
| 1 | `notice` | unit `uGUIPlInfo`, unit `uGUIGate`, simpul notifikasi `hud01` (tabel A2) |
| 2 | `tags` | unit `uGUILifeGauge`: nama dan HP di atas kepala (musuh dan sekutu) |
| 3 | `boss` | `hud00 [17] n_EmGauge`: bar jenderal kiri-atas |

**Tulisan patch** (prototipe: 6 tulisan, 348 byte):

- **Cave** di area nol `0x10640e0..0x1064214`, tepat setelah cave cheat (`0x1063f00`, 480 B).
  - Sisa ruang di area itu hanya 12 B. Masih ada `0x1063e58..0x1063f00` (168 B) kalau perlu.
- **5 slot vtable `+0x60`** (slot pointer utuh, di-rebase loader seperti `--no-shadows`):
  - `uGUIHud` dan `uGUIGuide` → stub "per instance";
  - `uGUIPlInfo`, `uGUIGate`, `uGUILifeGauge` → stub "per unit".

**Stub per unit:**

```
test byte [rip+LITE], bit      ; flag mati?
jz   <draw asli>               ; ya: lompat ke 0x1d77f0 / 0x47bba0, tidak ada yang lain
ret                            ; flag nyala: unit tidak digambar
```

**Stub per instance + rutin bersama** (kode lengkap ada di A6):

```
stub:    test byte [rip+LITE], mask ; jz <draw asli> ; r10 = daftar (indeks, bit) ; r11 = draw asli ; jmp rutin
rutin:   simpan rbx, r12-r15 ; tabel = [unit+0x110] ; jumlah = [[unit+0x100]+0x70]+0x44
         untuk tiap (indeks, bit) di daftar, bila bit menyala, indeks < jumlah, instance ada, dan Visible = 1:
             Visible = 0, catat pointer-nya (paling banyak 16)
         call <draw asli>(unit, ctx)
         nyalakan lagi Visible pada semua yang dicatat ; ret
```

**Daftar** (indeks diperiksa generator terhadap nama di file `.gui` milik pemain):

| File | Indeks dan bit |
|---|---|
| `hud00` | `(37, dialog)`, `(17, boss)` |
| `hud01` | `(3, 5, 6, 9, 10, 11, 12, 14, 15; notice)` |

**Kenapa slot draw dan bukan fungsi game:**

- Slot `+0x60` dipanggil tepat sebelum penelusuran gambar (`0x1d77f0` → `0xaea650` → `0xc25380`).
- Mengganti slot tidak mengubah byte fungsi mana pun. Jadi tiap fungsi game tetap native di `librecomp.so`.
- Pemanggil native memanggil slot lewat `b4s_recomp_call`. Alamat cave tidak ada di modul, jadi cave jalan di FEX.
  Cave lalu memanggil `0x1d77f0` (native lagi).
- Biaya satu putaran native → FEX → native ±0,6-1 µs (`recomp-bridge.md`, tabel biaya). Ada ±5 unit per frame, jadi
  ±5 µs per frame. Biaya ini juga ada saat flag mati.

### A5. Apakah logika game tetap aman?

| Pertanyaan | Jawaban | Status |
|---|---|---|
| Animasi kotak dialog tetap jalan? | Ya. Update (`0xc252b0`) tidak membaca bit `Visible` | Terverifikasi |
| Kode game melihat `Visible` yang berubah? | Tidak. Bit dimatikan hanya di dalam satu panggilan draw unit, lalu dinyalakan lagi. Kalau game memanggil setter `Visible` di frame lain, ia melihat nilainya sendiri. Jadi "stop" `0xc25880` jalan seperti biasa | Terverifikasi (kode cave), dengan satu syarat di bawah |
| Syarat: draw dan update unit yang sama tidak berjalan bersamaan di dua thread | MT Framework menjalankan fase move lalu fase draw per frame | **Dugaan**. Cek di HP: tidak ada kedip atau "kotak dialog muncul sesaat". Rencana B kalau gagal: patch penelusuran gambar `0xc25380` dengan bit cadangan (perlu varian modul) |
| Suara dialog tetap bunyi? | Tag suara `VREQ`, `IDFC` dan `IDFO` di teks pesan ditangani `sBasaraGUI` slot `+0x88` = `0x1e400` (perbandingan fourcc `0x51455256` dan seterusnya). Tag diproses saat pesan dipasang atau saat efek ketik maju (update), bukan saat digambar | Handler terverifikasi; fasenya **dugaan kuat**. Cek di HP |
| Game menunggu kotak dialog ditutup? | Tidak ada perubahan: urutan `Msg_in/wait/out` tetap jalan karena update dan timer tidak tersentuh | Dugaan kuat (dari A1). Cek di HP: dialog berikutnya datang tepat waktu |
| Misi, timer, panel interaktif? | Panel misi dan panel sistem/tutorial (yang menunggu tombol 了解) **tidak** disembunyikan. Gauge misi (`uGUIMultiGauge*`) juga tidak | Terverifikasi (daftar A2) |
| Nama di atas kepala: ada logika di draw-nya? | Draw `0x47bba0` hanya menghitung posisi layar (`0x20640`), memasang tekstur nama (`0x1d80c0`) dan posisi (`0xc3f030`), lalu menggambar. Melewatinya hanya melewati gambar | Terverifikasi (isi fungsi); tanpa efek logika = dugaan kuat |
| Prompt di `plinfo`/`hud01` (`t_Nagaosi`, tahan tombol) hilang? | Ya, petunjuknya hilang, tapi game tidak menunggu | Dugaan. Cek di HP |

### A6. Bukti prototipe (offline)

**Generator buangan.** `scratchpad\litetools\make_lite_hud_proto.py`, path lengkap
`C:\Users\DESAIN~1\AppData\Local\Temp\claude\F--\76c7fda0-65eb-43b3-b472-165e487b6bec\scratchpad\litetools\make_lite_hud_proto.py`.
Ia menulis `scratchpad\liteout\patches-litehud.bin`.

**Hasil:**

- `patches-litehud.bin: 6 writes, 348 B; caves 0x10640e0..0x1064214`.
- `check_patches.py build/out/boot-linked.bin patches-litehud.bin`: **OK** (cek loader).
- `check_patches.py ... patches-litehud.bin patches-cheats.bin --module build/dev45/librecomp-1.0.so`:
  - `patches-litehud.bin`: **"module: 0 functions native: OK"**, yaitu tidak ada fungsi modul yang tersentuh;
  - `patches-cheats.bin`: OK seperti biasa.
- Tidak tumpang tindih dengan satu pun file patch bawaan di `app/src/main/assets/boot/`, termasuk cheat.
- Disassembly cave dari file sudah dicek:
  - `movzx eax, byte [rip+…]` → `0x153df08`;
  - daftar `hud00` = `25 01 11 08 ff`;
  - `lea r11` → `0x1d77f0`;
  - stack tetap rata 16 byte sebelum `call r14`.

**Yang belum terbukti:**

- Perilaku di HP. Loader belum mengisi byte flag `0x153df08`.
- Tulisan patch ke alamat itu ditolak loader karena di luar segmen. Itu benar. Flag harus diisi `setup_lite_hud()`
  (langkah A8.2).

### A7. Performa: berapa yang dihemat

**Data (diukur):**

| Sumber | Angka |
|---|---|
| `build/phone-logs/20261207-d24-ringan` (Poco X6, Ringan 860x480, battle diam di gerbang, `BB_GPU_PROFILE`) | baris VS sprite GUI (`3cd93830`, `d754985c`): **75-94 draw/frame, 0,95-2,1 ms GPU**; total 1.116-1.655 draw/frame |
| `map-effects-cost.md` §4.1 | GUI/HUD ±100 draw, ±1,3 ms GPU; thread GPU X6 15 µs/draw, G99 33-50 µs/draw |
| Tester Infinix X6837 (Helio G99, Mali-G57, Super Ringan + bayangan mati, dev27) | draw battle median **533**, p90 859-916; thread GPU **±51-58 µs/draw** |

**Perkiraan elemen yang disembunyikan** (dugaan: satu objek tekstur/teks GUI ≈ satu draw; profil menunjukkan 66 draw
dalam 47 begin):

| Elemen | Draw per frame saat tampil |
|---|---|
| kotak dialog (bingkai, potret, nama, teks, efek) | ±6-10 |
| satu nama + HP di atas kepala | ±4-6 (tampil 1-6 sekaligus: ±5-30) |
| bar jenderal | ±6-8 |
| laporan battle / notifikasi | ±3-8 (sesekali) |

**Total saat ramai: ±20-50 draw/frame** (perkiraan). Saat diam tanpa dialog: hampir 0.

**Hematnya (perkiraan):**

| | Poco X6 (Ringan, ±1.100-1.650 draw) | Helio G99 (Super Ringan, ±530-900 draw) |
|---|---|---|
| Thread GPU (CPU) | 0,3-0,75 ms | 0,7-2,5 ms |
| Waktu GPU | 0,2-0,8 ms (sprite kecil, blending di ±10 % layar) | serupa atau sedikit lebih |
| CPU game (penelusuran gambar GUI, native) | ≤ 0,2 ms (dugaan) | ≤ 0,4 ms (dugaan) |
| Bagian dari frame 33 ms | ±1-3 % | ±2-7 % thread GPU saat banyak nama musuh |
| Biaya cave | ±5 µs | ±10 µs |

**Kesimpulan jujur:** hematnya kecil, dan sering di bawah noise fps. Nilai utamanya layar yang bersih (terutama di
layar HP yang kecil). Edisi Lite harus mendapat fps dari preset rendah (B6) dan dari paket kecil (memori, waktu muat),
bukan dari HUD.

**Cara mengukur (A8.5):**

- Pakai `BB_GPU_PROFILE=2`. Nyalakan dan matikan flag dari menu ≡ di battle yang sama, karena profil keluar tiap ±5 s.
- Bandingkan baris VS `3cd93830`/`d754985c` (draw, ms) dan `Frame stats` (µs/draw thread GPU).

### A8. Langkah implementasi

Langkah 1-6 sudah dibangun (tanpa sub-switch: owner memilih satu switch). Hasilnya di A10.

| # | Langkah | File | Status |
|---|---|---|---|
| 1 | **Generator** `make_lite_hud.py`, dari prototipe. Isinya: (a) cek byte asli di slot vtable (5 kelas, nilai draw yang diharapkan); (b) buka `ui\game.arc` milik pemain dan cocokkan nama indeks `hud00`/`hud01` (37 = `n_CenterCenter`, 17 = `n_EmGauge`, 3 = `Item`...); (c) cek tumpang tindih dengan `--against` seperti `make_cheats.py`; (d) tulis `app/src/main/assets/boot/patches-litehud.bin` | `tools/bbprobe/make_lite_hud.py` (baru) | Prototipe terverifikasi offline |
| 2 | **Loader** `setup_lite_hud()`, mencontoh `setup_cheats()`: hitung slot `+0x60` yang menunjuk ke area cave; cek halaman flag; isi byte flag dari env `B4S_LITE_HUD=dialog,notice,tags,boss` (atau `none`); ekspor `b4s_lite_hud_flags()`; baris log `B4S: lite HUD (patches-litehud.bin): flag 0x153df08 = 0x0f (dialog 1, notice 1, tags 1, boss 1)` | `runtime/b4s/loader.c` | Usulan |
| 3 | **JNI** `nativeLiteHud()` (bit, atau -1 tanpa file) dan `nativeSetLiteHud(int bits)` dengan log `Menu: lite hud = 0x0f (live)` | `runtime/b4s/app_android.c` | Usulan |
| 4 | **Launcher:** `AppFiles.LITE_HUD_PATCH = "patches-litehud.bin"` selalu masuk `patchLayers` (seperti cheat sejak dev42), setelah cheat. Pref `lite_hud` (bawaan: mati di APK biasa, nyala di Lite) dan `lite_hud_parts` (bawaan `dialog,notice,tags,boss`). `GameActivity` mengisi `B4S_LITE_HUD`. Setelan: **Pengaturan › Grafis › "Mode Lite (HUD minimal)"** plus layar kecil "Yang disembunyikan" berisi 4 centang: Dialog & laporan battle; Notifikasi; Nama & HP di atas kepala; Bar jenderal | `AppFiles.java`, `GameActivity.java`, `SettingsPage.java` / `SettingsMenu.java` | Usulan |
| 5 | **Menu ≡ dalam game:** di tab "Umum" (atau tab baru "Tampilan") satu switch utama dan 4 sub-switch. Langsung berlaku. Tidak disimpan; launcher yang menentukan di start berikutnya (sama dengan cheat) | `PauseMenu.java` | Usulan |
| 6 | **Uji offline:** `check_patches.py --module` dengan modul rilis, untuk tiap preset bawaan + noshadow + cheat + litehud. Uji urutan lapisan (pola `tools/app/check_wide_layer.py`). Opsional: jalankan cave di emulator CPU kecil (unicorn) dengan tabel instance palsu, untuk memastikan bit kembali | `tools/bbprobe/`, `tools/app/` | Usulan |
| 7 | **Dokumen:** `docs/graphics-presets.md` dan `CHANGELOG.md` | | Usulan |

### A9. Yang dicek di HP

- **Log:**
  - `Patches: … from …+cheats+litehud.bin`;
  - baris `B4S: lite HUD … flag …`;
  - `recomp: …` tanpa fungsi baru di FEX;
  - dengan `B4S_RECOMP_STATS=1`, target FEX baru hanya alamat cave `0x1064192` / `0x10641b2` / `0x10641d2` /
    `0x10641e0` / `0x10641ee`.
- **Layar** (Osaka, dan satu misi dengan banyak dialog):
  - potret, gauge, kill, combo dan minimap tetap tampil;
  - kotak dialog, laporan battle, notifikasi, nama di atas kepala dan bar jenderal hilang, sesuai pilihan.
- **Logika:**
  - suara dialog tetap terdengar;
  - matikan switch di tengah dialog: kotak muncul di posisi urutan yang benar, tidak mulai dari awal;
  - dialog berikutnya datang tepat waktu;
  - gerbang terbuka, misi selesai, panel misi dan tutorial muncul dan bisa ditutup;
  - sekali main sampai menang atau kalah.
- **Kedip:** tidak ada frame yang memunculkan kotak sekejap (syarat thread di A5).
- **Performa:** A/B sesuai A7, di Poco X6 dan satu HP G99 tester.

### A10. Yang dibangun (2026-12-09, sesuai keputusan owner)

**Keputusan owner (2026-12-09):**

- **Disembunyikan** saat battle (switch nyala):
  - `hud00 [37] n_CenterCenter`: kotak dialog berpotret (`SerihuM`), laporan battle (`SenkyoM`), pesan "tercapai"
    (`TasseiM`), 1P dan 2P;
  - notifikasi `hud01` (`Item`, `LevelUp`, `a_Arts`, `ParaUp00-03`, `MoneyPlus`, `MoneyPlus2`);
  - unit `uGUIPlInfo` (item/jurus didapat) dan `uGUIGate` (banner gerbang terbuka).
- **Tetap tampil:** nama dan bar HP di atas kepala (`uGUILifeGauge`; bar sekutu penting di misi kawal), bar jenderal
  kiri-atas (`hud00 [17]`), gauge pemain, kill, combo, minimap dan ikonnya, panel misi dan tutorial.
- **Satu switch** "HUD minimal": bawaan mati di APK biasa, nyala di B4S Lite. Bawaan itu hanya di
  `AppFiles.HUD_MINIMAL_DEFAULT` = `BuildConfig.HUD_MINIMAL_DEFAULT` (flavor, `app/build.gradle`).

**Byte flag `0x153df08`:** bit 1 `dialog`, bit 2 `notice`. Bit 4 (`tags`) dan 8 (`boss`) dicadangkan: file patch tidak
punya stub untuknya, jadi nilainya tidak berpengaruh.

| Bagian | File | Isi |
|---|---|---|
| Generator | `tools/bbprobe/make_patches.py --lite-hud` (pengganti prototipe A6) | Mengecek: byte draw `0x1d77f0`; isi slot `+0x60` tiap vtable; ada konstruktor yang memasang tiap vtable; nama instance di `ui\game.arc` milik pemain (37 = `n_CenterCenter`, 3 = `Item`...); cave di area nol R+X tanpa relokasi; flag setelah segmen data; tidak tumpang tindih dengan 21 file bawaan dan lapisan "Layar lebar" |
| File patch | `app/src/main/assets/boot/patches-litehud.bin` | 5 tulisan, 324 B: cave `0x10640e0..0x1064204` + 4 slot draw. Stub: `uGUIHud 0x1064192`, `uGUIGuide 0x10641b2`, `uGUIPlInfo 0x10641d2`, `uGUIGate 0x10641e0`. sha256 `5efad7c2…e036` |
| Loader | `runtime/b4s/loader.c` `setup_lite_hud()`, setelah `setup_cheats()` | Aktif hanya bila keempat slot menunjuk ke cave. `B4S_LITE_HUD`: `on`/`1`/`all`/`dialog,notice` = nyala, `none` atau kosong = mati. Ekspor `b4s_lite_hud_flag()`, `b4s_lite_hud_parts()`. Log `B4S: lite HUD (patches-litehud.bin): flag at image offset 0x153df08 = 0x03 (...)` |
| JNI | `runtime/b4s/app_android.c` | `nativeLiteHud()` (bit, atau -1 tanpa file), `nativeSetLiteHud(boolean)`; log `Menu: HUD minimal = 1 (live; flag 0x03)` |
| Launcher | `AppFiles`, `GameActivity`, `SettingsPage`, `PauseMenu` | Lapisan `patches-litehud.bin` selalu dipasang setelah cheat. `B4S_LITE_HUD` dari pref `lite_hud`. Pengaturan › Grafis › "HUD minimal". ≡ MENU › Umum: switch langsung, tidak disimpan (seperti cheat). Baris `HUD minimal: on/off` di baris device `game.log` |
| Uji cave | `tools/bbprobe/lite_hud_cave_test.c` | Menjalankan byte cave dari file patch di host x86-64 Linux pada unit GUI palsu |

**Beda dengan prototipe A6:** tanpa stub `uGUILifeGauge` dan tanpa entri `(17, boss)`. Target FEX baru di A9 tinggal empat
alamat stub di atas (`0x10641ee` tidak ada lagi).

**Uji di PC (semua lulus):**

- `check_patches.py` dengan modul 1.1 (`build/app-native/jniLibs/arm64-v8a/librecomp.so`):
  `patches-litehud.bin: 5 writes, 324 B; module: 0 functions native: OK`. Ke-21 file bawaan lain tetap OK.
- 44 file berlapis seperti buatan app: 11 file preset/resolusi × bayangan nyala/mati × dengan/tanpa "Layar lebar"
  1060x480, ditambah cheat dan litehud. Semua OK.
- `tools/app/check_wide_layer.py --layered` (kini ikut memasang litehud): OK. Fungsi per-frame layar lebar tetap native.
- `lite_hud_cave_test.c` (gcc dan clang, `-O1`/`-O2`): flag 0..255 × 4 kelas, tabel instance kecil, tanpa tabel, tanpa
  rGUI. Yang dicek:
  - instance yang disembunyikan hanya yang terdaftar, terlihat dan ada;
  - bit `Visible` kembali setelah draw, bit lain tidak tersentuh;
  - argumen dan nilai balik draw utuh;
  - register callee-saved utuh, stack rata 16 byte saat draw.
- Java: Gradle `compileReleaseJavaWithJavac` lulus.
- libmain (pohon `~/ag/flood/src` + `loader.c` dan `app_android.c` ini; `runtime/` dan `patches/` pohon itu sama md5
  dengan 6e133f4), dibangun di rn4qsla `~/ag/hud` dengan baris cmake/ninja `depth_build.sh`: 0 peringatan baru (0 di
  `loader.c`/`app_android.c`), sha256 `b361ddf1…dfb9` (21.121.024 B, stripped). Simbol JNI `nativeLiteHud`/
  `nativeSetLiteHud` ada. Perubahan flavor Lite (69e5b9a) di sisi native hanya `path_util.cpp`, jadi libmain gabungan
  dibangun ulang di akhir.

**Masih harus dicek di HP** (A9):

- Suara dialog tetap terdengar dengan switch nyala.
- Tidak macet setelah dialog yang disembunyikan: dialog berikutnya, gerbang, misi selesai datang tepat waktu.
- Switch di ≡ MENU › Umum langsung berlaku di tengah battle, ke dua arah, tanpa kedip.
- Log: `B4S: lite HUD ... = 0x00` (mati) atau `0x03` (nyala), dan `Menu: HUD minimal = ...`.

---

## Bagian B: APK Lite terpisah

### B1. Keadaan sekarang (terverifikasi)

- `app/build.gradle`:
  - `namespace` dan `applicationId` = `io.github.dezer04.b4s` (baris 11, 19);
  - versi dari `-Pb4sVersionCode/-Pb4sVersionName`, hanya arm64;
  - signing dari `-Pb4sSigning`;
  - hanya buildType `release`, **tanpa product flavor**.
- Nama app `@string/app_name` = "B4S Sumeragi"; ikon adaptif `mipmap-anydpi-v26/ic_launcher.xml`.
- Folder data satu definisi: `AppFiles.dataDir()` = `/sdcard/B4S` (`AppFiles.java:180-182`). Kode native tidak
  punya path tetap: `B4S_WORKDIR`, `B4S_LOG_FILE`, `B4S_RECOMP_BOOT` dan `BB_CONFIG` datang dari `GameActivity`.
  - Pengecualian: cadangan `/sdcard/B4S/user/gpu` di `path_util.cpp:105`, dipakai hanya bila folder GPU app gagal
    dibuat.

### B2. Yang rusak dengan `applicationIdSuffix ".lite"`

- **FileProvider, satu-satunya penghalang.**
  - Authority ditulis mati di `AndroidManifest.xml:64` (`io.github.dezer04.b4s.logs`) dan `LogProvider.java:20`.
  - Dua app dengan authority sama tidak bisa terpasang bersama (`INSTALL_FAILED_CONFLICTING_PROVIDER`).
  - Perbaikan: `${applicationId}.logs` di manifest, `BuildConfig.APPLICATION_ID + ".logs"` di Java.
- **Lainnya aman:**
  - nama paket di Java hanyalah nama kelas;
  - fungsi JNI mengikuti `namespace`, bukan `applicationId`;
  - SharedPreferences dan channel notifikasi per app;
  - `Updater.checkApk` menolak APK edisi lain lewat nama paket (`Updater.java:568-569`).
- **Skrip uji** menulis mati `PKG=io.github.dezer04.b4s` dan `D=/sdcard/B4S` (`tools/phone/battle_bench.sh:30-31`,
  `app_bench.sh`, `app_test.sh`, `menu_bench.sh`). Perlu override `PKG`/`D` lewat env.

### B3. Folder data: terpisah atau berbagi?

| | `/sdcard/B4S-Lite` terpisah (**disarankan**) | `/sdcard/B4S` berbagi |
|---|---|---|
| Save | Tidak berbagi; dipindah lewat Backup Save → Impor Save yang sudah ada | Berbagi langsung |
| Driver Turnip unduhan | Unduh lagi | Berbagi |
| `boot-linked.bin`, file patch bawaan | Dibuat sendiri (murah) | **Bahaya:** `refreshBundled` memasang ulang `boot/patches-*.bin` hanya saat `lastUpdateTime` app itu sendiri berubah (`LauncherActivity.java:1171-1193`). Dua app beda versi bisa memakai file patch versi lain dengan `librecomp.so`-nya sendiri |
| Log, env.txt | Terpisah | Reset & Bersihkan di satu app menghapus log app lain (`ResetClean.java:160-165`) |
| Data game | "Pilih Folder Game" bisa tetap menunjuk folder biasa atau folder kecil | sama |
| Izin "akses semua file" | Diminta lagi (per app) | Diminta lagi juga |
| Cache shader/pipeline | Selalu per app (folder privat) | sama |

### B4. Build

- **Gradle:** satu dimensi `edition` dengan flavor `full` dan `lite`. Untuk `lite`:
  - `applicationIdSuffix ".lite"`, `versionNameSuffix "-lite"`;
  - `buildConfigField`: `LITE`, `DATA_DIR` (`"B4S-Lite"`), `APK_PREFIX` (`"b4slite-"`);
  - resource `app/src/lite/res/` untuk nama ("B4S Lite") dan ikon.
- **`tools/app/build_apk.ps1`:**
  - sekarang menjalankan `assembleRelease` (baris 142) dan mengambil `apk\release` (153) → `build\apk\b4s-$Version-android-arm64.apk` (157);
  - usulan parameter `-Edition full|lite|both`:
    - task `assembleFullRelease`/`assembleLiteRelease`;
    - native dibangun sekali, karena librari keduanya identik;
    - versionCode dan kunci rilis yang sama.

### B5. Updater, Recompa, Kirim Log

- **Updater:**
  - mengambil semua aset `b4s-*.apk` (`Updater.java:276-297`);
  - satu aset: dipakai;
  - beberapa: yang berakhiran `-android-arm64.apk`;
  - kalau tidak tepat satu: rilis dilewati.
  - **Maka aset `b4s-lite-*.apk` di rilis yang sama merusak update semua klien biasa yang sudah terpasang**, karena
    nama aset rilis sekarang tidak berakhiran `-android-arm64` (`docs/release/CHECKLIST.md:25`).
- **Saran:** aset Lite bernama **`b4slite-<versi>.apk`**.
  - Klien lama dan baru mengabaikannya, begitu juga pola Recompa `(?i)^b4s-.*\.apk$` (`recompa.json:15`).
  - Updater Lite memakai `BuildConfig.APK_PREFIX`.
  - Satu rilis, satu versionCode, dua APK.
  - Kalau owner ingin `b4s-lite-`: aset biasa harus berakhiran `-android-arm64.apk`, aset Lite tidak, dan pola
    Recompa menjadi `(?i)^b4s-\d.*\.apk$`.
- **Recompa:**
  - satu listing per repo GitHub, dengan satu `asset_pattern`;
  - listing kedua (dugaan) butuh repo kedua, misalnya `PotatoRecomp/B4S-Lite` khusus rilis;
  - saran: Recompa tetap untuk APK biasa dulu.
- **Kirim Log:**
  - `LogShare.makeZip` menulis `b4s-log-<VERSION_NAME>-<stamp>.zip`;
  - dengan `versionNameSuffix "-lite"` namanya jadi `b4s-log-1.x-lite-…`. Itu terbaca jelas, dan glob pengarsipan
    tester `b4s-log-*` tetap jalan;
  - tambahkan `applicationId` ke `device.txt`.

### B6. Bawaan khusus Lite (semua di `AppFiles`)

| Setelan | Sekarang | Lite |
|---|---|---|
| Preset | Kualitas bila belum dipilih (`presetChoice`) | `recommendedPreset(gpu)`, atau Super Ringan |
| Bayangan | nyala (`:424`) | mati |
| Frame generation | sudah mati bawaan (`FrameGenSetting.java:43-44`) | mati dan disembunyikan |
| FPS | 30 | 30 |
| HUD minimal | mati | **nyala** (`lite_hud` = `BuildConfig.LITE`) |
| Env | | `B4S_EDITION=lite`; `BB_MODS_DIR` harus bisa daftar folder kalau Lite juga memakai stub (bagian C) |

**Usaha:** ±2-3 hari:

- ±1,5 hari kode;
- ±0,5-1 hari uji HP:
  - pasang berdampingan;
  - update dari rilis uji dengan dua aset;
  - Kirim Log dari keduanya;
  - pindah save.

### B7. Yang sudah dibangun (2026-12-09, worktree `wt-flavor`)

Keputusan owner 2026-12-09: app kedua yang terpasang berdampingan, folder data `/sdcard/B4S-Lite`, aset rilis
`b4slite-<versi>.apk`, bawaan Super Ringan + bayangan mati + 30 fps, frame generation disembunyikan, HUD minimal nyala.

**Kode:**

| Bagian | Isi |
|---|---|
| `app/build.gradle` | dimensi `edition`, flavor `normal` (app lama) dan `lite` (`applicationIdSuffix ".lite"`, `versionNameSuffix "-lite"`). `BuildConfig`: `LITE`, `DATA_DIR` (`B4S` / `B4S-Lite`), `APK_PREFIX` (`b4s-` / `b4slite-`), `HUD_MINIMAL_DEFAULT` (false / true) |
| `app/src/lite/res/` | nama "B4S Lite" dan ikon dengan lencana emas "LITE" (logo yang sama, sedikit naik) |
| `AndroidManifest.xml`, `LogProvider` | authority `${applicationId}.logs` / `BuildConfig.APPLICATION_ID + ".logs"`. Tidak ada `taskAffinity`; proses `:game` dan affinity bawaan sudah per paket |
| `AppFiles` | `dataDir()` = `/sdcard/` + `DATA_DIR` (save, boot, driver, log, `env.txt`, `basara.ini` ikut). `PRESET_DEFAULT` (Lite: Super Ringan) dan `SHADOWS_DEFAULT` (Lite: mati) hanya bila pemain belum memilih |
| `SettingsPage`, `FrameGenSetting` | Lite: grup "Frame generation" tidak tampil, `on()` selalu false (env.txt `B4S_FRAMEGEN` tetap bisa untuk uji) |
| `Updater` | aset `APK_PREFIX*.apk`: app biasa tetap `b4s-*`, Lite `b4slite-*`. Aset Lite tidak terhitung oleh app biasa, jadi rilis dengan dua APK tidak dilewati |
| `LauncherActivity`, `UpdateFlow`, `LogShare` | teks yang menyebut nama app/folder memakai `app_name` / `DATA_DIR` (di Lite: "B4S Lite", `B4S-Lite`), supaya pemain mencari app yang benar di Pengaturan HP |
| `path_util.cpp` (native) | cadangan folder cache GPU (hanya bila folder privat app gagal dibuat) = `$B4S_WORKDIR/user/gpu`, tidak lagi `/sdcard/B4S/user/gpu` tetap; tanpa env (uji adb) tetap yang lama. Selain ini native sudah mengambil semua path dari launcher (`B4S_WORKDIR`, `B4S_LOG_FILE`, `B4S_RECOMP_BOOT`, `BB_CONFIG`, `BB_GPU_USER_DIR`) |
| `tools/app/build_apk.ps1` | `-Edition normal\|lite\|both` (bawaan `normal`): `b4s-<ver>-android-arm64.apk`, `b4slite-<ver>-android-arm64.apk`, kunci sama (`-Signing`) |
| `tools/phone/*.sh` | `PKG` dan `D` bisa di-override env (Lite: `PKG=io.github.dezer04.b4s.lite D=/sdcard/B4S-Lite`); `am start` memakai nama kelas lengkap |

**Untuk agen HUD minimal:** getter-nya membaca `BuildConfig.HUD_MINIMAL_DEFAULT` sebagai nilai bawaan pref (false di
app biasa, true di Lite), misalnya `static final boolean LITE_HUD_DEFAULT = BuildConfig.HUD_MINIMAL_DEFAULT;` di
`AppFiles`.

**Build lokal** (kunci debug, versi 1.1 / code 108, librari native 1.1 dari `build/app-native` pohon utama):

| APK | Paket | Label | versionName | SHA-256 |
|---|---|---|---|---|
| `build/apk/b4s-1.1-android-arm64.apk` | `io.github.dezer04.b4s` | B4S Sumeragi | 1.1 | `81cf6204…6f13` |
| `build/apk/b4slite-1.1-android-arm64.apk` | `io.github.dezer04.b4s.lite` | B4S Lite | 1.1-lite | `c43dedd6…a0df` |

- `apksigner verify`: keduanya v2, `CN=Android Debug` (`c0bebd10…`).
- Provider: `io.github.dezer04.b4s.logs` dan `io.github.dezer04.b4s.lite.logs`.

**APK biasa tetap sama perilakunya (terverifikasi):**

- dump `aapt dump xmltree AndroidManifest.xml` dan `aapt dump badging`: **byte-identik** dengan rilis 1.1;
- 55 entri APK (di luar `META-INF`): semua CRC sama dengan rilis 1.1 (aset, `resources.arsc`, ikon, 8 librari
  native, driver Turnip), kecuali `classes.dex`;
- `classes.dex` dibandingkan (dexdump, indeks dinormalisasi) dengan build pohon yang sama tanpa perubahan (yang juga
  sama CRC-nya dengan rilis 1.1): hanya ada field konstanta baru (`BuildConfig.*`, `PRESET_DEFAULT`,
  `SHADOWS_DEFAULT`, `Updater.APK_PREFIX`; javac menyisipkan nilainya, jadi `dataDir()`, `presetChoice()`,
  `shadowsChoice()`, `FrameGenSetting.on()`, `Updater` dan authority tidak berubah satu instruksi pun) dan 5 teks
  yang kini dirangkai dari `R.string.app_name` (= "B4S Sumeragi", teksnya sama).

**libmain (build host):** pohon `~/ag/flood/src` (libmain-nya = libmain 1.1, `3bfba7c1…`; sumber `runtime/`
sama dengan `6e133f4` kecuali file ini) + `path_util.cpp` baru, di `~/ag/flavor` (baris cmake `depth_build.sh`, kunci build bersama): `~/ag/flavor/out/libmain-flavor.so`,
21.119.552 byte, SHA-256 `0072103fd81ce3013ae8e12ced0b0df3981146d8f22e461ec81b3dc80f41d939`, 0 peringatan baru
dibanding build 1.1. APK lokal di atas
masih membawa libmain 1.1; libmain baru ini dipasang saat build rilis berikutnya. Tanpa itu Lite tetap aman: cadangan
lama hanya dipakai bila folder privat app gagal dibuat.

**Rilis:**

- Aset: `b4s-<versi>.apk` + `.sha256` seperti biasa, dan `b4slite-<versi>.apk` + `b4slite-<versi>.apk.sha256`, satu
  versionCode.
- Bila SHA-256 juga ditulis di teks rilis: satu baris per APK yang **menyebut nama asetnya**. Satu nilai saja tanpa
  nama dipakai kedua app, dan update Lite lalu gagal di cek SHA-256.
- Recompa: `recompa.json` tetap `(?i)^b4s-.*\.apk$` (tidak cocok dengan `b4slite-`). Listing kedua butuh manifest
  Recompa sendiri dengan `"asset_pattern": "(?i)^b4slite-.*\\.apk$"`, nama "B4S Lite" dan petunjuk folder
  `/sdcard/B4S-Lite`. Kalau Recompa hanya membaca satu `recompa.json` per repo (dugaan), itu berarti repo kedua (mis.
  `PotatoRecomp/B4S-Lite`, khusus rilis, menunjuk ke rilis yang sama atau salinannya).

**Yang dicek di HP:**

- Pasang `b4s-…` dan `b4slite-…` berdampingan (tidak ada `INSTALL_FAILED_CONFLICTING_PROVIDER`); dua ikon, "B4S
  Sumeragi" dan "B4S Lite" dengan lencana.
- Izin "akses semua file" di Lite (cari "B4S Lite" di daftar). Lite membuat `/sdcard/B4S-Lite/` (`boot/`, `logs/`,
  `user/`), `/sdcard/B4S` tidak tersentuh. "Pilih Folder Game" bisa menunjuk `/sdcard/B4S/CUSA01159` milik app biasa.
- Lite baru: Pengaturan › Grafis menunjukkan Super Ringan, Bayangan mati, tanpa grup "Frame generation"; Performa:
  Batas FPS 30. Baris device di `game.log`: `app 1.1-lite (108)`, `Super Ringan (…360p…)`, `shadows off`.
- Kirim Log dari tiap app: zip `b4s-log-1.1-…` / `b4s-log-1.1-lite-…`, isinya log app itu sendiri.
- Save: Backup Save di satu app (`/sdcard/Download/B4S-save-*.zip`), Impor Save di app lain.
- App biasa: semua seperti 1.1 (folder `/sdcard/B4S`, setelan lama tetap).

---

## Bagian C: Paket game yang diperkecil

### C1. Apa yang memakan ruang (terverifikasi, ukuran desimal)

Total `uroot` = **30,02 GB**, cocok dengan angka "29,9 GB base + update".

| Bagian | GB | Catatan |
|---|---|---|
| `nativePS4/movie` (153 mp4) | 8,56 | semua 1920x1080 H.264 ±10,5 Mbit/s, 107,6 menit |
| `rom/st` (panggung) | 8,44 | 5,54 arsip misi + 2,90 varian `pNNN` |
| `rom/pl` | 3,87 | |
| `rom/em` | 2,99 | |
| `sound` (1.248 `.sspr` + 119 `.stqr`) | 4,01 | BGM 2,16; suara 0,88; suara drama 0,54; event 0,42 |
| `rom/ui` | 1,04 | |
| `sa/PS4` (100 paket shader `SPK`) | 0,62 | wajib |
| `rom/demo` | 0,39 | demo real-time |
| lain-lain (eboot, modul, sce_sys…) | ±0,07 | |

**Film per kelompok:**

| Kelompok | File | GB | Isi |
|---|---|---|---|
| `evs` | 61 | 6,45 | cutscene cerita (81,6 menit) |
| `evm` | 43 | 0,84 | |
| `evp` | 40 | 0,56 | intro panggung |
| `op_01`, `op_02` | 2 | 0,34 | |
| `end_02` | 1 | 0,30 | |
| latar menu | 3 | 0,06 | |

**Isi `.arc`** (17,4 GB terkompresi):

| Tipe | GB |
|---|---|
| tekstur (`0x241F5DEB`) | 15,19 |
| shader | 0,62 |
| model | 0,53 |
| motion | 0,52 |
| SE | 0,33 |
| pesan GMD | 0,08 |

**Temuan utama: ±11,5 GB isi arsip adalah duplikat.**

- Entri dengan nama, tipe dan ukuran sama ada di arsip lain. Tiap arsip misi membawa salinan data panggung dan
  karakter bersama.
- Sampel 1.500 pasangan: semuanya identik byte per byte.

### C2. Apa yang terjadi kalau file hilang

**Lapisan file** (terverifikasi, `runtime/pcport/runtime_file.c`):

- file yang tidak ada → log `Runtime: open(...) -> not found` (baris 516, 537) dan `ENOENT`;
- `sceKernelOpen` mengembalikan kode Orbis `0x80020002`;
- file di `BB_MODS_DIR` menang atas mode folder dan `.pkg`. Jadi file stub bisa dilapis tanpa kode baru.

**Mesin game sudah tahan beberapa file hilang** (diukur, 613 log HP):

- `sa/PS4/mNNN_ex.arc` (787 kali) dan `briefing_ex.arc` (533);
- `.pmc`, `.lmt` dan `.tex` lepas;
- `bgm_op_01.stqr`.
- Di soak fake-GPU, `bgm_system.sspr` hilang dan game tetap jalan 60 fps.

**Tapi `.arc` misi, model atau tekstur yang hilang** kemungkinan meninggalkan resource null → crash atau macet
(dugaan). **Jangan hapus `.arc`; perkecil isinya di tempat.**

**Film** (terverifikasi, `avplayer_android.cpp`):

- `AddSource` (baris 1252) mengembalikan -1 untuk file yang hilang (1258-1261) dan tidak mengirim `StateReady`.
- `op_01.mp4` **harus** ada. Tanpa frame-nya, layar kosong setelah logo Capcom (`phase3-renderer.md:30-34`).
- Suara film selalu diberikan ke game sebagai stereo S16. Jadi film encode-ulang stereo aman.
- **Stub:** mp4 milik kita sendiri, 1 frame hitam + ±0,1 s AAC hening, ±5 KB. Kita boleh mengirimnya di APK.
  **Koreksi 2026-12-09:** stub sependek itu justru membuat game macet; yang dibangun adalah klip pengganti di runtime
  (C6).
  - Lebih rapi lagi: fallback runtime. Kalau `AddSource` gagal membuka film dan setelan Lite nyala, putar stub
    bawaan.
  - Usaha 0,5-1 hari. Alur "film dilewati" = dugaan, uji di mode cerita.

**Suara:** ATRAC9 hanya bisa di-decode (LibAtrac9). Tidak ada encoder terbuka, jadi suara tidak bisa diperkecil.
Hanya suara galeri (0,41 GB) yang mungkin dibuang, dan itu pun dugaan.

### C3. Validasi launcher (terverifikasi dari kode)

- **Klasifikasi `.pkg`** hanya dari `param.sfo` (`GamePreparer.check`, `PkgInfo.java:61-73`):
  - `gd` = base, `gp` 01.02 = update;
  - harus fake-signed;
  - **tanpa cek daftar file atau ukuran**.
- **`prepare()`:**
  - butuh base **dan** update;
  - menyalin `eboot.bin`, `libc.prx`, `libSceFios2.prx` dan `param.sfo`;
  - `boot-linked.bin` harus sama dengan `BootLinker.EXPECTED_SHA256` (`f905f2f1…`, `BootLinker.java:51`). Itu
    satu-satunya cek isi, jadi **eboot harus tetap resmi**.
- **pkgfs saat start:** CRC-32 dari 3 file sampel per paket, yang dipilih dari paket yang sama. Jadi paket kecil
  tetap konsisten dengan dirinya sendiri dan lolos.
- **Mode folder:** hanya butuh eboot, dua modul, `param.sfo` dan hash boot.

| Paket | Lolos sekarang? |
|---|---|
| base `.pkg` kecil + update 01.02 resmi | Ya |
| folder kecil | Ya |
| satu `.pkg` gabungan kecil (base dengan 01.02 di dalamnya) | **Tidak** ("update tidak ada") |

**Perubahan yang perlu:**

1. Terima `update == null` kalau eboot base menghasilkan boot file yang terverifikasi. 0,5-1 hari, termasuk pemilih
   file.
2. Daftar opsional "file penting" (hanya path, metadata kita sendiri). Ia memberi peringatan kalau paket kecil
   kehilangan `.arc`, `sa` atau suara non-galeri, tapi mengizinkan film dan file galeri hilang.
3. Fallback stub film.
4. Pemilih folder data untuk Lite.

**Paket "reduced" pihak ketiga:** tidak ada di PC ini. Desain di atas menerima paket atau folder apa pun yang
kehilangan file yang memang ditoleransi game. Kita tidak mengirim, menunjuk atau memeriksa paket pihak ketiga.

### C4. Ukuran setelah tiap langkah (perkiraan dari statistik header; awal 30,02 GB)

| Langkah | Hasil (GB) | Risiko |
|---|---|---|
| A. Stub film `ev*`, `end`, `op_02`; `op_01`, latar menu dan route tetap | **21,7** | cutscene cerita hilang; rendah-sedang |
| A'. Sebagai ganti A: encode-ulang semua film ke 854x480 ±1,2 Mbit/s + AAC stereo | 22,5 | rendah |
| C. Dedup arsip (lossless) saja | 18,5 | rendah untuk game; kode baru di lapisan file |
| A + C | **±10,2** | |
| A + C + buang mip teratas tekstur unik ≥ 1024 px (di luar `ui\` dan `effect\`) | **±7,7** | sedang. Gambarnya sama dengan `B4S_TEX_MEM=low` (`mali-texture-memory.md`); tata letak tiling mip = dugaan |
| + buang suara galeri | ±7,25 | mode Galeri bisa bisu atau macet |

**Batas bawah ±7 GB.** Suara (4,0 GB, tidak bisa di-encode ulang) dan shader (0,62 GB) saja sudah 4,6 GB.

**Tidak sepadan:**

- kompresi ulang zlib-9 atau zopfli: beberapa persen saja;
- bahasa lain: tidak ada, semua GMD bahasa 0;
- konten trial: tidak ada folder-nya.

### C5. Alat reduce (dari dump milik pemain sendiri)

**Masukan:**

- PC: Python `tools/reduce/`, membaca folder dump;
- atau HP: Java lewat `PkgFileSystem`/`OverlayFs`, seperti mode ekstrak.

**Keluaran:**

- folder (misalnya `/sdcard/B4S-Lite/CUSA01159/`) + `lite.json` (profil, versi alat, SHA-256 eboot dan
  `param.sfo`);
- **bukan fPKG**: kita hanya punya pembaca, dan penulis PFS/PFSC/XTS adalah kerja besar. Mode folder sudah menerima
  folder seperti ini.

**Langkah:**

1. Salin apa adanya: eboot, `sce_module`, `sce_sys`, `sa`, `sound`, `BasaraShader`, `system`.
2. Film: encode-ulang (ffmpeg di PC), atau tinggalkan dan andalkan stub runtime.
3. **Buang mip teratas** untuk tekstur yang punya mip, ≥ 1024 px, pangkat dua, satu layer, di luar `ui\` dan `effect\`:
   - tulis ulang header TEX v0x9d: mip−1, w/2, h/2, tabel offset digeser;
   - kompres ulang;
   - bangun ulang arsip.
   - **Buktikan dulu** dengan satu arsip panggung lewat `BB_MODS_DIR` dan tangkapan layar.
4. **Dedup:**
   - manifest per arsip (header asli) + paket blob beralamat isi;
   - `runtime_file.c` melayani tiap `.arc` sebagai file virtual. Mekanismenya sama dengan Mode B di
     `patch-indo-plan.md` §2.2, jadi kodenya bisa dibagi;
   - uji PC: tiap arsip virtual harus punya hash yang sama dengan aslinya.

**Di HP:** dedup + mip strip menyentuh ±4,6 GB terkompresi (±20 menit deflate, perkiraan). Paket 30 GB harus ada
selama proses.

### C6. Dibangun: tahap 1, film cutscene dibuang (2026-12-09)

**Keputusan owner:** film cutscene dibuang (encode-ulang 480p nanti saja). Alat reduce hanya untuk pengembangan: di
luar repo dan APK.

**Cara game memutar film** (terverifikasi dari disassembly eboot v1.02, belum dari HP):

| Langkah | Alamat | Kalau film hilang / rusak |
|---|---|---|
| Manajer film minta resource `rMovieOnDisk` (file dibuka, ukurannya diambil, hanya path-nya disimpan, ditutup; log HP: open + fstat + close, tanpa read) | 0x986f90, 0xdc830d, 0xd4d6e0 | file **hilang** atau **0 byte** (koreksi 2026-12-09: pemuat `0xdc8316`): resource gagal (flag 0x10), manajer menunggu di state 1 **selamanya** |
| uMovie: `sceAvPlayerAddSource` | 0xb3add0 | gagal → state 9 → tutup → diam (0); sama dengan akhir film normal |
| uMovie: prefill 17 gambar ke ring 20 slot (satu per update) atau voice film penuh, baru "siap" | 0xb3d6b0 | player berhenti sebelum itu → state 9 juga |
| Manajer: tunggu uMovie "siap"/"main", tanpa batas waktu; tombol skip baru dibaca sesudahnya | 0x9879a0, 0x987b10 | uMovie diam → manajer menunggu di state 5 **selamanya** |

Jadi tanpa bantuan runtime: file hilang = macet (resource), file 0 byte = macet (resource; dulu ditulis "AddSource
gagal", salah: `lite-white-screen-2026-12-09.md` bagian 0), stub mp4 1 frame =
macet (prefill tidak pernah penuh). Ini cocok dengan catatan lama: tanpa frame film, layar hitam setelah logo Capcom
(`phase3-renderer.md`, juga di rilis PC). Stub yang aman tanpa runtime harus ≥ 17 frame (≥ 0,6 s).

**Runtime, `B4S_MOVIE_MISSING=skip|off`** (bawaan `skip`):

- `pcport/runtime_file.c`: `nativePS4/movie/<nama>.mp4` yang **tidak ada** (atau 0 byte) dibuka, di-stat dan lolos
  `access()` sebagai file pengganti kecil baca-saja (`<user>/b4s-missing-movie.stand-in`, 94 byte teks). Resource game
  jadi termuat. File lain yang hilang tetap `ENOENT`; tulis ke game tetap `EROFS`.
  - **Koreksi 2026-12-09:** versi pertama memakai file **kosong**. Pemuat game menolak file 0 byte, jadi di HP mode
    cerita macet di intro panggung `evp` pertama (layar putih/hitam) dan klip tidak pernah diputar. Lihat
    `lite-white-screen-2026-12-09.md` bagian 0.
- `gpu/compat/avplayer_android.cpp`: film yang hilang, 0 byte, tidak bisa dibuka MediaExtractor, tanpa gambar, atau
  gambarnya < 1 s diputar sebagai **klip pengganti**: 18 gambar hitam 1920x1080 (jarak 1001/30 ms) + 600 ms senyap
  stereo 48 kHz, lewat antrean dan event yang sama dengan film biasa. Game mem-prefill, memutar, lalu lanjut ±1,2-1,5 s
  kemudian, seperti sesudah film pendek. Suara film lewat voice film game sendiri (senyap), jadi state suaranya sama
  dengan film biasa; BGM film dan teks ikut berakhir lewat jalur "film selesai" manajer (dugaan, cek di HP). Menu yang
  film latarnya hilang: klip diulang (latar hitam).
- `off`: perilaku lama (untuk A/B). Data lengkap tidak terpengaruh: semua film game ≥ 4,8 MB dan beberapa detik.

**Launcher:** tidak ada yang mendaftar atau memeriksa film. "Pilih Folder Game" hanya butuh `eboot.bin` +
`sce_sys/param.sfo`; `BootStatus`/`canGenerate` hanya eboot, dua modul dan param.sfo; `prepareMenuTargetMod` hanya
membaca `RenderTargetTexture_ps4.rtex` (bukan film, tetap dibawa). Diuji di PC (`BootTest build/status` pada folder
kecil): boot-linked.bin terverifikasi (`f905f2f1…`), status "ready". `.pkg` base kecil + update 01.02 resmi diterima
(C3); satu `.pkg` gabungan kecil belum (butuh "update == null").

**Alat reduce** (dev, di luar repo: `F:\basara_work\b4s-devtools\reduce\reduce.py`): hard link semua file kecuali film
profil; film dibuang (atau `--movies empty` = file 0 byte). Profil `cutscenes`: `ev*.mp4` (evs, evm, evp), `end_02`,
`op_02`; tetap: `op_01`, `route_*`, latar menu `cs-bg_00`/`fr-bg_00`/`gl-bg_00`, `.rtex`. Hasil dari dump owner:

| | File | GB |
|---|---|---|
| Asli (`uroot`) | 7.885 | 30,02 |
| Dibuang (146 film) | | 8,35 |
| **Folder kecil** (`F:\PS4\CUSA01159-lite`, lokal) | 7.739 | **21,68** (72,2 %) |

**Uji tanpa HP:** `tools/app/movietest/run.sh` (Linux PC, gcc dan clang, ASan+UBSan, lulus): lapisan file + AvPlayer
(NDK palsu) + model mesin state uMovie/manajer dari disassembly di atas. `skip`: film hilang / 0 byte / rusak /
1 frame / 1 frame + 5 s suara selesai dalam 1,43-1,48 s, dengan dan tanpa suara (18 gambar, 4 potong senyap); klip
menu berulang (68 gambar dalam 2,6 s) sampai ditutup; film normal tetap dengan stream-nya sendiri. `off`: model macet
di state 1 (hilang) dan 5 (0 byte, 1 frame). Model = bacaan kita atas kode game, bukan game-nya. **Koreksi
2026-12-09:** model itu belum punya cek ukuran pemuat. Model sekarang punya, dan `off` macet di state 1 juga untuk file
0 byte.

**Build:** libmain dari pohon 1.1 di rn4qsla (`~/ag/flood/src`, `runtime/` sama md5 dengan 6e133f4, 1.722 file) + 3 file
ini, di `~/ag/reduce`: `build/reduce/libmain.so` (stripped, 21.125.120 byte, sha256 `0cd88b8b…ea7f94`), 280 warning
seperti build flood/depth, tidak ada yang baru. Belum dipasang di APK.

**Tidak diuji di PC:** rilis PC (krixsan, pemutar FFmpeg) bukan runtime kita, jadi tidak bisa menguji perubahan ini;
build Windows dari pohon kita tidak disiapkan, dan menavigasi menu butuh input di desktop owner.

**Cek di HP** (folder kecil, `B4S_MOVIE_MISSING` bawaan):

1. Mode cerita: cutscene `evs`/`evm` terlewati (layar hitam ±1-2 s), game lanjut, tidak macet; suara/BGM sesudahnya
   normal; tidak ada subtitle yatim.
2. Free Battle: intro panggung `evp` terlewati, battle mulai.
3. Ending (`end_02`) dan `op_02` (kalau muncul di judul/galeri): terlewati.
4. Galeri/teater film: tiap film = ±1 s hitam lalu kembali ke daftar; status "terbuka" tetap.
5. Menu (dengan profil `all-movies`): latar menu hitam statis, menu bisa dipakai, tidak crash.
6. A/B: `B4S_MOVIE_MISSING=off` di env.txt harus macet di cutscene pertama (membuktikan jalurnya).
7. Data lengkap: film tetap diputar normal (tidak ada baris "skip clip" di log).

### C7. Watchdog film: decoder video HP tidak memberi gambar (issue #1, 2026-12-09)

**Laporan** (GitHub issue PotatoRecomp/B4S-Android#1 "Blackscreen"): POCO F4 (Xiaomi 22021211RG, Snapdragon 870,
Adreno 650, Android 13), app 1.0 (103), game dari folder ekstrak. Pertama kali jalan 30 fps, sesudahnya layar hitam
terus. Dua log: TurnipZ (36 s) dan Turnip bawaan (24 s).

**Terverifikasi dari kedua log:**

- `op_01.mp4` dibuka lewat MediaCodec ("2 streams, 110442 ms", sama dengan dump kita), player start, event 0x2 dan
  0x3, lalu baris format audio.
- Baris `video 1920x1080, planes ...` **tidak pernah muncul**. Di log baik dari HP bertipe sama
  (`b4s-log-1.0-20261209-085518.zip`) baris itu langsung sesudah baris audio. Tidak ada baris "no decoder" atau
  "cannot start": decoder video dibuat, dikonfigurasi dan start tanpa error, lalu tidak memberi satu gambar pun.
- Game tetap present 30 fps. uMovie menunggu prefill 17 gambar, manajer film menunggu di state 5 tanpa batas waktu
  (C6), jadi layar hitam selamanya.
- Kode lama mengabaikan error dari `dequeueInputBuffer`/`dequeueOutputBuffer`: kode negatif dianggap "coba lagi",
  dan `AMEDIACODEC_ERROR_INSUFFICIENT_RESOURCE` (1100) / `_RECLAIMED` (1101) yang bernilai positif dibaca sebagai indeks
  buffer. Error decoder yang datang sesudah start tidak tercatat di log dan tidak ditangani.
- Semua 153 film game: H.264 High (profile 100) level 4.2, 1920x1080, dengan B-frame. Sampel video terbesar 1,98 MB
  (`evp034_20`); sampel pertama `op_01` 100 KB.

**Dugaan (tanpa logcat, belum terbukti):** decoder hardware Qualcomm (Codec2) gagal sesudah start (misalnya sumber
daya habis atau di-reclaim) atau macet. "Pertama jalan, sesudahnya hitam terus, juga dengan driver lain" lebih cocok
dengan keadaan di sisi HP daripada dengan bug timing di runtime. Contohnya sesi decoder hardware yang belum dilepas
layanan codec, aplikasi lain yang memegang decoder, atau `op_01.mp4` hasil ekstrak yang rusak (ukuran asli 139.371.287
byte). Di dalam proses kita hanya ada satu decoder video hardware saat film pertama, jadi batas jumlah instance tidak
tercapai oleh kita sendiri.

**Yang dibangun** (`gpu/compat/avplayer_android.cpp`, `B4S_MOVIE_WATCHDOG=on|off`, bawaan `on`; `off` = tanpa
pemulihan, seperti dulu):

1. Decoder video yang tidak bisa start, melapor error, selesai tanpa gambar, atau tidak memberi gambar dalam 2,5 s
   waktu jalan diganti, berurutan:
   - decoder software menurut nama: `c2.android.avc.decoder`, lalu `OMX.google.h264.decoder`. Ada juga tabel untuk
     hevc, vp9, vp8, av1 dan mpeg4, untuk film mod;
   - kalau itu juga gagal: klip pengganti C6 (18 gambar hitam + hening) lewat antrean dan event biasa, jadi game lanjut.
2. Satu baris log per langkah, dengan nama decoder dan alasannya:
   - `Runtime: AvPlayer <film>: video decoder <nama>: <alasan>; retrying with the software decoder <nama>
     (B4S_MOVIE_WATCHDOG)`;
   - `... video decoder <nama> (software): <alasan>; the movie is played as a 600 ms black, silent clip so the game
     goes on (B4S_MOVIE_WATCHDOG)`.
3. **Kenapa 2,5 s.** Gambar pertama butuh key frame + kedalaman reorder (≤ 4 frame di 1080p level 4.2):
   - perkiraan 0,1-0,3 s di HP, decoder software di HP lemah < 0,5 s;
   - baca sampel awal (≤ 2 MB) dari /sdcard < 0,3 s.
   - Jadi 2,5 s = ±5x kasus terlambat. Waktu dihitung sejak decoder start. Jeda (Pause) tidak dihitung, dan selang
     > 50 ms antara dua putaran loop (proses dibekukan atau suspend) dihitung 50 ms. Film yang gagal total = ±2,5 s +
     2,5 s hitam, lalu klip.
   - `B4S_MOVIE_WATCHDOG_MS=<ms>` (500-30000) mengubahnya.
4. **Suara tetap konsisten.**
   - Yang sudah dipegang game dan yang menunggu di antrean host tetap.
   - File dibaca ulang dari key frame sebelum gambar terakhir (dari awal kalau belum ada gambar), dan decoder audio
     di-flush.
   - Gambar dan suara yang datang lagi sampai titik itu dibuang, jadi tidak ada yang diberikan dua kali.
   - Jam player dimulai ulang kalau game belum dapat gambar (jam game belum jalan).
   - Error decoder video di tengah film: decoder software melanjutkan dari posisi itu. Error decoder suara: film lanjut
     tanpa suara.
5. Error codec dikenali (termasuk 1100/1101) di semua panggilan dequeue/queue; kodenya tidak lagi dibaca sebagai
   buffer.
6. `B4S_MOVIE_DECODER=sw`: decoder software sejak awal (untuk uji di HP, atau penolong tester).
7. Log trace kini menyebut decoder yang dipakai per film: `decoders: video <nama>, sound <nama>`.

**Pelepasan decoder (dicek):**

- Decoder dibuat di thread decoder per `Start` dan dilepas di akhir thread itu; `Close`/`Stop` menunggu thread itu.
  Tidak ada kebocoran di dalam proses (uji PC menghitung decoder terbuka: 0 sesudah tiap film).
- **Celah:** keluar game (SDL quit → `_Exit(0)`) dan swipe dari Recents (`onTaskRemoved` → `killProcess`) tidak
  melepas decoder. Pembersihan diserahkan ke layanan codec saat proses mati.
- **Sekarang:** `b4s_avplayer_shutdown(300)` menghentikan thread decoder dan menunggu sampai 300 ms sampai semua
  decoder lepas, sebelum `_Exit` (`gpu/shim/bbgpu.cpp`) dan sebelum `killProcess` lewat
  `GameActivity.nativeReleaseMedia()` (`GameSessionService.onTaskRemoved`, `GameActivity.onDestroy`).

**Uji PC** (`tools/app/movietest/run.sh`, Linux, gcc dan clang, ASan+UBSan, lulus). Lapisan NDK palsu kini punya
extractor dengan sampel dan decoder palsu:

| Film uji | Hasil |
|---|---|
| decoder jalan | gambar dari decoder sistem, tanpa langkah |
| gambar pertama 1,5 s | tetap decoder sistem (di bawah batas) |
| macet (tidak pernah memberi gambar), dengan/tanpa suara | 2,6 s: decoder software, film utuh dari gambar 0; 93 potong suara, tidak ada yang dua kali |
| error di output pertama (1101), configure ditolak, tidak ada decoder | langsung decoder software, gambar pertama 0,13 s |
| error sesudah 40 gambar | decoder software melanjutkan: 90 gambar, urut, tidak ada yang dua kali |
| software juga macet, dengan/tanpa suara | 5,1 s: klip (18 hitam), game selesai |
| tidak ada decoder software | 2,6 s: klip |
| film menu berulang, semua macet | klip berulang sampai scene menutupnya |
| game berakhir saat film jalan | 0 decoder terbuka sesudah `b4s_avplayer_shutdown` |
| `B4S_MOVIE_WATCHDOG=off` | macet di state 5 seperti dulu, tanpa crash karena kode error |

**Build:** libmain dari pohon 1.1 di rn4qsla (`~/ag/combo/src` = runtime aca38a0) + 3 file runtime ini, di
`~/ag/moviewd`: `build/moviewd/libmain.so` (stripped, 21.141.696 byte, sha256 `660aa9f2…7337d5b`). Warning sama
dengan build combo (280), tidak ada di file yang disentuh. Belum dipasang di APK; APK baru juga butuh perubahan Java
(`nativeReleaseMedia`) dan teks "Yang baru".

**Cek di HP:**

1. POCO F4 pelapor: log harus punya `video decoder c2.qti.avc.decoder: ...; retrying with the software decoder
   c2.android.avc.decoder`, lalu `video 1920x1080`, dan film tampil sesudah ±2,5 s hitam. Kalau muncul baris "black,
   silent clip", decoder software pun tidak memberi gambar: curigai file `op_01.mp4` (cek ukurannya), ekstrak ulang.
2. HP normal (Poco X6): tidak ada baris `B4S_MOVIE_WATCHDOG`; ada `decoders: video c2.qti.avc.decoder, sound
   c2.android.aac.decoder`; film pembuka tetap 30/30.
3. `B4S_MOVIE_DECODER=sw` di env.txt: film pembuka dan cutscene tetap jalan dengan decoder software (cek beban CPU dan
   apakah tersendat).
4. Keluar lewat "Keluar" lalu Main lagi, juga sesudah swipe dari Recents: film pembuka tampil tiap kali. Di log keluar
   ada `AvPlayer: 1 movie(s) stopped as the game ends, 0 decoder(s) still open`.
5. A/B: `B4S_MOVIE_WATCHDOG=off` mengembalikan perilaku lama.

### C8. Dibangun: tahap 2, data kembar disimpan sekali (dedup tanpa kehilangan, 2026-12-09)

**Hasil:** folder kecil tahap 1 (21,68 GB) jadi **9,36 GB** (8,72 GiB; 43 % dari tahap 1, 31,2 % dari dump asli
30,02 GB). Byte yang dibaca game tidak berubah satu pun (diverifikasi di PC, lihat bawah). Belum diuji di HP.

**Di mana data kembarnya** (diukur di folder tahap 1, semua file dibaca, ukuran desimal):

| Jenis | GB | Keterangan |
|---|---|---|
| Arsip `.arc` | 17,40 | 6.324 arsip, 203.531 entri, semua ARC v7, tanpa celah/ekor |
| Entri yang sama byte-per-byte dengan entri di arsip lain | **11,90** | 156.622 entri; tekstur 10,95 GB. Yang berbeda hanya 5,48 GB |
| per folder: `rom/st` / `rom/em` / `rom/pl` / `rom/ui` / `rom/demo` | 6,83 / 2,55 / 1,86 / 0,52 / 0,15 | dari 8,43 / 2,98 / 3,87 / 1,04 / 0,39 |
| per ukuran entri: < 4 KiB / 4-64 KiB / 64 KiB-1 MiB / ≥ 1 MiB | 0,09 / 0,90 / 6,25 / 4,67 | |
| File utuh yang kembar | 1,45 | 616 salinan (`rom/pl` 0,58, `rom/em` 0,45, `sound` 0,42) |
| Blok 4 KiB yang sama **di dalam** entri yang berbeda | 0,075 | tidak sepadan |
| Shader `sa/PS4` | 0,62 | **tidak ada** yang kembar |

Nama entri yang sama hampir selalu berarti isi yang sama (hanya 1 dari 52.637 nama punya dua isi). Jadi
**satuan dedup = potongan file**: header + tabel entri arsip, tiap entri (byte tersimpan, sudah zlib), dan file non-arsip
utuh. Potongan lebih kecil (blok) hanya menambah 0,075 GB.

**Aturan alat:** file di `nativePS4/` (kecuali `movie/` dan `sa/`, yang dibaca app dan persiapan shader lewat path host)
yang punya ≥ 64 KiB potongan kembar **dikeluarkan dari folder** dan disajikan dari pack. File lain tetap file biasa
(hard link). Ambang 64 KiB vs 1 byte: 5.352 vs 5.859 file virtual, selisih ukuran hanya 9 MB.

| | File | GB |
|---|---|---|
| Dump asli (`uroot`) | 7.885 | 30,02 |
| Tahap 1 (tanpa 146 film) | 7.739 | 21,68 |
| Tahap 2: file biasa (hard link) | 2.387 | 5,07 |
| Tahap 2: `b4s-dedup/` (4 pack + index 1,63 MB) untuk 5.352 file (16,60 GB) | 5 | 4,29 |
| **Folder tahap 2** (`F:\PS4\CUSA01159-lite2`, lokal) | 2.393 | **9,36** |

**Format** (`runtime/b4s/dedupfs.h`; semua little-endian):

- `<game>/b4s-dedup/index.b4sd`: header 96 byte (`B4SDEDUP`, versi 1, jumlah file/pack/segmen, set id 16 byte,
  total byte, CRC-32 seluruh index), lalu tabel: ukuran tiap pack; file (path, ukuran, segmen pertama, jumlah segmen),
  diurutkan menurut path dengan A-Z dilipat ke a-z; segmen 16 byte (offset di file, panjang, offset di pack | nomor
  pack << 48), berurutan dan tanpa celah; SHA-256 tiap file asli; path.
- `pack-000.b4sp` … `pack-003.b4sp` (masing-masing ≤ 1 GiB): header 64 byte (`B4SDPACK`, nomor, set id yang sama
  dengan index), lalu data. Tiap potongan yang berbeda disimpan sekali, berurutan menurut file yang pertama memakainya,
  jadi file yang dibaca dari awal ke akhir kebanyakan juga membaca pack berurutan.
- Angka di folder ini: 69.056 segmen (12,9 per file, median 9); panjang segmen rata-rata 240 KB (median 62 KB);
  saat file dibaca dari awal sampai akhir ada 11,9 lompatan per file (satu per ±261 KB).
- Satu index pusat (bukan manifest di samping tiap file): lookup di memori, tanpa `open` gagal atau scan folder
  `fix_case` untuk file virtual, dan satu titik cek (CRC, ukuran dan set id tiap pack) saat start.
- Mode B patch Indo (`patch-indo-plan.md` §2.2) bisa memakai jalur baca yang sama nanti (file virtual = daftar
  segmen); segmen yang menunjuk ke file game lain belum ada, jadi itu belum dibangun.

**Runtime** (`pcport/runtime_file.c` + `b4s/dedupfs.c`, mode folder saja; mode `.pkg` tidak berubah):

- `B4S_DEDUP=auto` (bawaan): index dibaca saat start kalau `b4s-dedup/index.b4sd` ada. Log:
  `Runtime: dedup: 5352 files (16.60 GB) served from 4 packs (4.29 GB) in .../b4s-dedup (B4S_DEDUP=auto)`.
- Path di index (`/app0`, `/hostapp` atau relatif; huruf besar/kecil, `//` dan `./` diabaikan) dilayani dari pack:
  open, stat/fstat (ukuran asli, baca-saja), access, read, pread, lseek, dan daftar folder (Fios) yang menyertakan file
  virtual. File `BB_MODS_DIR` tetap menang. File yang tidak ada di index berjalan persis seperti dulu.
- Baca: binary search segmen, lalu `pread` langsung ke buffer game per segmen (tanpa salinan atau cache tambahan; page
  cache kernel tetap bekerja). EFAULT dicoba ulang seperti `read_retrying`. Aman untuk banyak thread.
- Tiap file yang dibuka membuka sendiri pack yang dibacanya saat dibaca pertama kali, jadi read-ahead kernel per file
  sama seperti file aslinya. `B4S_DEDUP=shared`: satu descriptor per pack untuk semua (tanpa `open` tambahan; untuk
  A/B di HP). `B4S_DEDUP=off`: index diabaikan (file virtual jadi "not found").
- Index rusak, pack kurang byte, pack hilang atau pack dari index lain: seluruh dedup ditolak dengan satu baris log
  `Runtime: dedup: ... cannot be used (...): ... copy the game folder again`.
- Saat keluar: `Runtime: dedup: N opens, M reads (X MB, Y segments per read), P pack opens (0 failed), 0 read errors`.

**Alat reduce** (dev, di luar repo, `F:\basara_work\b4s-devtools\reduce\reduce.py --dedup`, versi 2): pass 1 membaca
dan meng-hash semua potongan, pass 2 menulis pack (tiap potongan di-hash ulang saat disalin) lalu index. Hanya menulis
file baru dengan nama sementara lalu rename; dump tetap baca-saja. Hasil sama untuk masukan sama. 925 s di HDD ini.

**Verifikasi di PC** (`tools/app/deduptest`, kode runtime yang sama dikompilasi untuk Linux/WSL, membaca `F:\PS4`
langsung):

- `run.sh` (gcc dan clang, ASan + UBSan): folder buatan (tanpa data game) ditulis oleh penulis format kedua di C, lalu
  dibaca dengan semua cara di atas; `B4S_DEDUP` bawaan, `shared`, `off`, dan file mod di atas file virtual; index
  rusak, index terpotong, pack kurang 1 byte, pack index lain, pack hilang: ditolak. Lulus. `movietest/run.sh` tetap
  lulus.
- `dedup_test verify` pada folder tahap 2 vs dump asli (`F:\PS4\CUSA01159\uroot`), semua file:
  - **7.739 file diperiksa, 21,68 GB, 0 berbeda**: 5.352 file dari index (16,60 GB) dan 2.387 file biasa, dibaca lewat
    `runtime_file.c` (open, fstat, read dengan langkah acak 1 B-3 MiB) dan dibandingkan SHA-256-nya dengan file asli.
    146 film yang memang dibuang alat dilewati. SHA-256 yang dicatat index juga sama.
  - 342.528 `pread` acak (64 per file, 4 thread pada satu descriptor; 1 B-4 MiB, seperempatnya melintasi batas
    segmen, sebagian melewati akhir file) + 16 `lseek`+`read` per file: semua sama dengan byte asli.
  - 736 daftar folder (getdents) sama dengan aslinya (selain film yang dibuang, dan `b4s-dedup`/`b4s-lite.json` di
    akar).
  - 781 s (baca file asli dari HDD 334 s, lewat lapisan 245 s, baca acak 139 s); 39.800 open pack, 0 gagal, 0 error.

**Performa** (`dedup_test bench`: 300 file dari index, 1,00 GB, 12,8 segmen per file; pack dan file asli yang sama
disalin sementara ke ext4 WSL lalu dihapus; i5-13400; lapisan file yang sama untuk kedua sisi):

| Uji | dedup | file biasa |
|---|---|---|
| `pread` 4 KiB, 1 / 4 thread | 0,8 / 1,0 µs | 0,9 / 1,0 µs |
| `pread` 64 KiB, 1 / 4 thread | 4,6 / 4,9 µs | 5,1 / 6,1 µs |
| `pread` 1 MiB, 1 / 4 thread | 53 / 58 µs | 60 / 80 µs |
| baca file utuh (1 MiB per read), cache hangat | 10,4 GB/s | 10,7 GB/s |
| open + fstat + close | 0,6 µs | 1,6 µs |
| open + `pread` 4 KiB + close (termasuk open pack) | 2,3 µs | 2,1 µs |
| baca file utuh, cache dingin (`posix_fadvise` DONTNEED, 3 kali) | 34-47 MB/s | 44-74 MB/s |

- **Cache hangat: tidak ada biaya yang terukur.** Binary search + satu `pread` tambahan bila satu baca melintasi batas
  segmen (1,15 segmen per baca acak). `B4S_DEDUP=shared` sama.
- **Cache dingin: lebih lambat di PC ini** (disk virtual WSL, tiap I/O mahal): file yang dibaca dari awal ke akhir
  melompat ±12 kali (satu per ±260 KB), dan tiap lompatan = I/O baru. Tata letak tidak bisa menghapus lompatan itu tanpa
  membuang hasilnya (simulasi: potongan bersama < 64 KiB disimpan ulang per file → lompatan 12 → 9,2 per file, pack
  +1 GB; < 256 KiB → 1,7 lompatan tapi pack 9,2 GB).
- **Perkiraan HP (dugaan, belum diukur).** Log Poco X6 mode ekstrak (`pkg-fast-read.md`): saat muat game membaca
  13-29 MB/s, ±125 KB per baca; panggilan baca 2-3 ms per MB dan hanya 3-6 % dari waktu muat. Muat battle ±152 MB =
  ±580 lompatan; kalau tiap lompatan = satu baca tambahan (±0,3 ms di `/sdcard`), tambahannya ±0,15-0,2 s saat cache
  dingin, pada muat yang kerja loader-nya saja ≥ 1,5 s. Jadi paling banyak beberapa persen lebih lambat saat dingin,
  sama saat hangat. Potongan yang dipakai banyak arsip (karakter, data panggung) cukup sekali di page cache, jadi muat
  berikutnya bisa lebih cepat dan RAM untuk cache lebih hemat. Harus dicek di HP (langkah 4 di bawah).

**Build:** libmain dari pohon 1.1 di rn4qsla (`~/ag/combo2/src`, `runtime/` sama md5 dengan HEAD 3e16efb, 1.724
file) + 4 file ini, di `~/ag/dedup`: `build/dedup/libmain.so` (di worktree `wt-dedup`; stripped, 21.154.880 byte, sha256
`e36c92f4…75b504`). 280 warning seperti build combo2, tidak ada yang baru; di file yang disentuh hanya `_GNU_SOURCE`
yang sudah ada. Belum dipasang di APK.

**Cek di HP:**

1. Salin **seluruh** `CUSA01159-lite2` (9,36 GB, termasuk `b4s-dedup/`) ke HP, pilih lewat "Pilih Folder Game".
2. Log start harus punya baris `Runtime: dedup: 5352 files ... (B4S_DEDUP=auto)`. Kalau ada `cannot be used`: salinan
   belum lengkap (cek ukuran keempat pack).
3. Judul, menu, Free Battle Osaka dan satu panggung cerita: tidak ada `open(...) -> not found` untuk `.arc`; tidak ada
   crash atau tekstur aneh.
4. Waktu muat: stopwatch dari 出陣 sampai battle mulai, folder tahap 1 vs tahap 2 (HP dingin, 2-3 kali). Harus hampir
   sama; muat kedua di sesi yang sama bisa lebih cepat (potongan bersama sudah di page cache).
5. Di battle: tidak ada stutter baru saat streaming; suara normal (98 file suara ikut virtual).
6. Baris akhir `Runtime: dedup: ... 0 read errors`, `pack opens (0 failed)`.
7. A/B: `B4S_DEDUP=shared` di env.txt (bandingkan waktu muat); `B4S_DEDUP=off` harus gagal memuat (membuktikan jalurnya).
8. Persiapan shader (`sa/` tetap file biasa) dan menu RT mod (`movie/`) tetap jalan.

**Hasil HP pertama (2026-12-09):** layar putih (auto) / hitam (shared) sesudah memilih karakter di mode cerita.
Penyebabnya bukan dedup (VERIFY bersih), tapi pengganti film `evp` yang kosong (koreksi di C6). Diagnostik dan
perbaikannya ada di `lite-white-screen-2026-12-09.md`.

---

## Bagian D: Urutan yang disarankan

1. **HUD minimal** (A8 langkah 1-6) di APK biasa sebagai setelan.
   - Paling murah dan paling terlihat.
   - Tidak bergantung pada APK Lite.
2. **APK Lite** (bagian B) dengan bawaan B6 dan HUD minimal nyala.
3. **Paket kecil tahap 1:** stub film runtime, terima paket/folder kecil dengan peringatan file penting, alat reduce
   PC untuk film. Hasil ±22 GB.
4. **Tahap 2:** dedup arsip (±10 GB), bersama Mode B patch Indo. **Dibangun (C8): 9,36 GB**, belum diuji di HP.
5. **Tahap 3:** buang mip teratas setelah uji satu arsip di HP (±7,7 GB).
6. Reducer di HP hanya kalau owner ingin pemain tanpa PC.

## Pertanyaan untuk owner

1. **HUD:**
   - Bar jenderal kiri-atas ikut disembunyikan?
   - Nama dan HP **sekutu** di atas kepala ikut hilang. Bisa diterima, karena di misi kawal informasinya hilang?
   - Panel misi dan panel tutorial tetap tampil (karena menunggu tombol). Setuju?
   - Daftar notifikasi `hud01` (naik level, jurus baru, parameter naik, item, uang) disembunyikan, sedangkan prompt
     tombol, kuda dan adu pedang tetap. Setuju?
2. HUD minimal juga sebagai setelan di **APK biasa**? (Saran: ya.) Di menu ≡: satu switch, atau satu switch + 4 sub-switch?
3. Mau bonus "Sembunyikan semua HUD" (sakelar bawaan game) untuk tangkapan layar?
4. **APK Lite:**
   - Folder data terpisah `/sdcard/B4S-Lite` (saran), atau berbagi `/sdcard/B4S`?
   - Nama aset `b4slite-*.apk` (saran), atau `b4s-lite-*`, yang mengubah nama aset biasa?
   - Recompa satu listing atau dua (repo kedua)?
5. **Paket kecil:**
   - Cutscene tetap ada (encode-ulang 480p) atau dibuang (stub)?
   - Mode Galeri boleh rusak?
   - Reduce hanya di PC, atau juga di HP?
   - Keluaran folder (bukan `.pkg`) bisa diterima?
   - "pkg yang sudah di-reduce" yang dimaksud itu paket pihak ketiga yang beredar? Kita tidak bisa mengirim atau
     menautkannya; app cukup menerima paket/folder yang kehilangan file yang ditoleransi.
6. Bawaan Lite: Super Ringan + bayangan mati + 30 fps + frame generation disembunyikan. Setuju?

## Lampiran: alat scratch (sementara, tidak di repo)

Folder `C:\Users\DESAIN~1\AppData\Local\Temp\claude\F--\76c7fda0-65eb-43b3-b472-165e487b6bec\scratchpad\`:

| Path | Isi |
|---|---|
| `litetools\lt.py`, `vt.py`, `classes.py` | disassembly, referensi rip, vtable, kelas → DTI → konstruktor → vtable (memakai `re\image.bin` dan `re\slots.pkl` sesi sebelumnya) |
| `litetools\guilist.py`, `guiext.py`, `gstr.py`, `guiinst.py`, `guidump.py` | daftar `.gui` di semua arsip, ekstrak ke `litegui\` (data game, hanya scratch), nama simpul, pohon instance |
| `litetools\guiprof.py` | baris profil GPU GUI dari `game.log` |
| `litetools\make_lite_hud_proto.py`, `liteout\patches-litehud.bin` | prototipe A6 |
| `litefork2tools\`, `litefork2\` | inventaris ukuran, statistik tekstur, duplikat, film (bagian C; statistik saja) |
| `dedup\measure.py`, `analyze.py`, `indexstats.py`, `layout_sim.py` | C8: ukur duplikat (hash per entri, hanya di scratch), statistik index, simulasi tata letak |
| `lite\g99a\`, `lite\garnet\` | dua zip tester yang diekstrak (data tidak tepercaya) |
