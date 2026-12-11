# Layar lebar (widescreen) tanpa gambar gepeng: riset 2026-12-08 (agent WIDESCREEN)

**Pertanyaan.** HP sekarang sekitar 20:9 (Poco X6: 2712x1220 = 2,22:1). Game merender 16:9, jadi kiri dan kanan
hitam. Owner ingin "penuhi layar" tanpa menarik gambar: render target lebih lebar, FOV horizontal lebih lebar
(Hor+, FOV vertikal tetap), HUD tetap rapi.

**Jawaban singkat.** Bisa, dan murah di sisi patch.

- Game sendiri menghitung aspek kamera dari ukuran render tiap frame. Kamera memakai FOV **vertikal**.
- Jadi patch resolusi krixsan dengan ukuran lebar (misalnya 1060x480) sudah memberi Hor+. Tidak perlu patch kamera.
- Frustum culling dibangun dari matriks proyeksi itu sendiri. Jadi objek di tepi kiri/kanan ikut tergambar. Ini beda
  dengan Utage, yang melebarkan kamera di renderer tanpa sepengetahuan game.
- Satu pengecualian: `uMotionCamera` dengan `mFovType` horizontal (kamera event/cutscene). Di layar lebar ia jadi
  Vert- (atas-bawah terpotong, tidak gepeng). Ada patch opsional `--hor-plus-motion-camera`.
- HUD: GUI MT Framework punya mode skala per elemen dan jangkar (alignment) ke tepi layar.
- **Diuji di Poco X6** (bagian 12): Ringan di 1060x480, battle Osaka. 3D tidak gepeng. Tanpa perbaikan GUI semua 2D
  melebar 1,24x. Dengan `--gui-uniform` HUD battle proporsional dan menempel di pojok. Tapi menu yang tidak berjangkar
  (layar persiapan, menu utama) tertinggal di area 16:9 kiri. Itu langkah RE berikutnya.
- **Biaya diukur:** 29,0-29,5 fps (HP hangat, big core dibatasi 1,5 GHz), draw +18 % (1.205 → 1.420 per frame).
  Ringan lebar bertahan di sekitar 30 di X6. Kualitas lebar tidak disarankan di X6.
- **Update 2026-12-09 (bagian 14):** menu ternyata berjangkar LeftTop (bukan tanpa jangkar). `--gui-center` menulis ulang
  titik jangkar `0xaec2d0`: LeftTop = tepi kiri layout 16:9 yang di tengah layar, HUD battle (`uGUIHud`,
  `uGUICannonGauge`) tetap. Masuk layer "Layar lebar" (14 tulisan) dan butuh modul baru `af64190e…` (varian
  `g_aec2d0_p94995ff8`). Belum diuji di HP.

"Terverifikasi" = dibaca di image v1.02 (disassembly). "Diukur" = log HP. "Perkiraan" = hitungan.

## 1. Kelayakan

| Bagian | Status | Catatan |
|---|---|---|
| Ukuran render lebar | Terverifikasi | 8 tulisan ukuran di inisialisasi sRender (patch krixsan). Ukuran bebas, asal kelipatan 20 px |
| Aspek kamera 3D | Terverifikasi | Diambil dari ukuran render tiap frame (sCamera). Tanpa konstanta 16/9 di game |
| FOV | Terverifikasi | Vertikal di builder `0x9d9d50`. Hasilnya Hor+ otomatis |
| Culling | Terverifikasi | Frustum viewport dari `1/m00` dan `1/m11` matriks proyeksi (`0xd90b80`) |
| Kamera event `mFovType` | Terverifikasi | Vert- tanpa patch. Patch opsional tersedia (di bawah FEX tanpa varian modul) |
| HUD battle | Diukur (prototipe) | `--gui-uniform`: proporsional, menempel di pojok (rasio minimap 0,916 vs 0,91 di 16:9) |
| Menu tanpa jangkar | Diukur (masalah) | Dengan `--gui-uniform` tertinggal di area 16:9 kiri; tanpa itu melebar 1,24x |
| Presenter | Tidak perlu diubah | `FitImage` sudah tanpa bar bila bentuk swapchain sama dengan frame |
| App Android | Perlu perubahan kecil | `gameRenderSize`, ukuran view, layer patch ukuran lebar |

## 2. Dari mana aspek dan proyeksi kamera datang (terverifikasi)

**Ukuran render.** sRender (singleton di `0x1521d10`) menyimpan ukuran layar di `+0xb8/+0xbc` dan `+0xc0/+0xc4`.
Patch resolusi krixsan menulis angka-angka ini di tiga fungsi inisialisasi (`0xdbc2e0`, `0xdbcad0`, `0xdbd080`):
`0xdbc322`, `0xdbc32d`, `0xdbc362`, `0xdbcbeb`, `0xdbd21d`, `0xdbd227`, `0xdbd28a`, `0xdbd294`.

**uCamera** (vtable `0x13d1b10`, daftar properti `0xa7f640`, konstruktor `0xa7f510`):

| Properti | Offset | Bawaan |
|---|---|---|
| `mFarPlane` | +0x40 | 4.000.000 |
| `mNearPlane` | +0x44 | 16 |
| `mAspect` | +0x48 | 1,0 |
| `mFov` | +0x4c | 40 (derajat) |
| `mCameraPos`, `mCameraUp`, `mTargetPos` | +0x50, +0x60, +0x70 | |

Di image tidak ada float 16/9 (`0x3fe38e39`) sama sekali. Aspek selalu dihitung.

**sCamera** (singleton `0x1521a90`). Update-nya (`0xd91ee0`) jalan tiap frame untuk 8 viewport:

1. `0xd90990` mengisi `mRegion` viewport (+0x28, l/t/r/b) dari:
   - ukuran render (sRender `+0xb8/+0xbc`, disalin ke layar sCamera `+0xd30`), atau
   - ukuran scene texture bila viewport punya (`mpSceneTexture` +0x18; menu), lalu
   - dibagi sesuai `mMode` (layar penuh, setengah, seperempat; split screen).
2. `aspect = lebar region / tinggi region`. Tanpa scene texture dikali `0xdc20e0` (selalu 1,0).
   Mode `0xa` memakai `mVirtualRect` (+0xd40), yang konstruktor isi 2x ukuran render. Aspeknya sama.
3. `camera->mAspect (+0x48) = aspect` (`0xd92022`).
4. Proyeksi diambil dari vtable kamera `+0xa8`, view dari `+0xa0`, disimpan di viewport (+0xa0 view, +0xe0 proyeksi).
5. `0xd90b80` membangun frustum culling dari matriks itu (`near/m00`, `near/m11` di `0xd90c71`, `0xd90c89`).

**Proyeksi** (implementasi `+0xa8`):

| Fungsi | Dipakai oleh | Isi |
|---|---|---|
| `0x1d2ca0` | kamera game (vtable `0x12f06c0`, `0x13ab580`, `0x13b50a0`) | `0x9d9d50(near, far, mFov*π/180, mAspect)` |
| `0xae8a50` | kamera MT lain (vtable `0x13d3b80`) | sama |
| `0xb394e0` | `uMotionCamera` (vtable `0x13d6170`, `0x12f3930`) | sama, lalu bila `mFovType` (+0xe4) ≠ 0: `m00 *= mAspect`, `m11 *= mAspect` |
| `0xb3e3d0` | `uOrthoCamera` | ortografis, bukan untuk layar 3D utama |

`0x9d9d50` = perspektif RH: `m11 = 1/tan(fov/2)`, `m00 = m11/aspect`. Jadi `mFov` = **FOV vertikal**.

**Artinya:**

- Render 1060x480: aspek 2,21. FOV vertikal tetap, FOV horizontal melebar. Dengan `mFov` 40°: 65,8° → 77,6°.
- Lingkaran tetap bulat. Tidak ada yang ditarik.
- `uMotionCamera` dengan `mFovType` menjaga FOV horizontal. Di 20:9 gambar jadi "zoom": atas-bawah terpotong ~20 %.
  Tidak gepeng, tapi kepala karakter bisa terpotong di cutscene.
- Pemakai lain `0x9d9d50` (lampu sorot, bayangan spot, tekstur proyeksi, `uScreenSpace`) punya aspek sendiri (1,0
  atau ukuran teksturnya). Tidak terkait layar.

## 3. Lapisan 2D (terverifikasi kodenya; hasil akhir tergantung data)

**cGUI.** Fungsi skala `0xaea860` menghitung `sx = lebar layar / 1920`, `sy = tinggi layar / 1080` (ukuran acuan dari
konfigurasi layout `+0x80/+0x84`). Lalu tabel 11 mode (`cGUI +0x21c + 8*mode`):

- tarik (sx, sy), seragam min(sx, sy), seragam max(sx, sy), dan versi yang dijepit ke 1;
- patch krixsan di `0xaea909` membuka jepitan itu (perlu untuk 540p/480p).

Tiap instance GUI punya dua properti (`cGUIInstNull`, string di `0x1104763`, `0x110476d`):

- **`ResolutionAdjust`** (bit di `+0x93`; dipakai di `0xc28d8b`): mode skala mana dari tabel tadi.
- **`Alignment`** (bit 8-11 di `+0x91`; dipakai di `0xc288cc`): jangkar. `0xaec2d0` menghitung 9 titik jangkar
  (kiri-atas, atas-tengah, ..., kanan-bawah) dari persegi layar sebenarnya.

Jadi mesin GUI-nya **sudah mendukung** layar non-16:9: elemen dengan alignment menempel ke tepi layar, dan mode
seragam menjaga bentuknya. Elemen dengan mode "tarik" akan melebar 1,24x.

**Nilai di data game (terverifikasi: 91 file `.gui` di `rom/ui/*.arc`, dibaca parameter `Alignment` dan
`ResolutionAdjust` per instance):**

- File GUI didesain di 1280x720 (header `+0x98`).
- 40 file memakai alignment/mode. Hampir semuanya `ResolutionAdjust = 3`, dengan `Alignment` 5 (tengah-tengah),
  1 (kiri-atas) atau 3 (kanan-atas). Contoh: `target`, `act_button`, `mission`, `gate`, `iki`, `pause2`, `win00`,
  `title`, `titlemenu` (kiri-atas), `nagure` (kiri-atas), `icon` (kanan-atas). Satu file mode 8 (`gallery_weplist`).
- 51 file tanpa keduanya (bawaan 0), termasuk HUD utama `hud00` (wajah, gauge nyawa, kill), `hud01`, `plinfo`,
  `cannon`, dan sebagian besar menu (`charasele*`, `stage_sel*`, `pause`, `settei`, `weplist`...). Elemen itu
  mengikuti transform akar layout. Hasilnya di layar lebar hanya bisa dipastikan di HP.
  **Koreksi 2026-12-09 (bagian 14.1):** dibaca ulang per pohon instance, menu-menu ini punya akar `n_LeftTop` dengan
  Alignment 1 dan ResolutionAdjust 3, `pause` berakar CenterCenter; yang benar-benar Alignment 0 adalah akar gauge
  `hud00` (`n_LeftBottom`, `n_EmGauge`, `n_RightBottom`), `stage_sel_ps4`, `stage_sel_jpnmap`, `titlmotif`.
- Nama node `n_LeftTop` (37 kali) dan `n_CenterCenter`/`CenterCenter` (41) menunjukkan pembuat data memang
  menyusun HUD per pojok.

**Mode 3 setelah patch krixsan.** Aslinya mode 3 = `(max(1, sx), max(1, sy))`: di PS4 1080p hasilnya (1, 1). Patch
unclamp krixsan (perlu untuk 540p/480p) membuatnya `(sx, sy)`. Di 16:9 sama saja. Di 1060x480: `sx = 0,552`,
`sy = 0,444`: **elemen mode 3 jadi 1,24x lebih lebar** (lingkaran jadi oval). Perbaikannya ada di prototipe:
`--gui-uniform` (bagian 12).

**Proyeksi HUD dunia** (nama musuh, bar HP, lock-on; `0x1d8bc0`, situs `0x1d8f57`): titik 3D → ruang desain
1920x1080 lewat matriks kamera yang sudah lebar. Lalu cGUI menskalakan ke layar. Posisi benar selama lapisan itu
memakai skala tarik.

**Efek 2D di node GUI** (`0x1d9604`, perbaikan Razz): posisi dibagi `(W/1280, H/720)` per sumbu. Tetap benar di
ukuran lebar.

**sPrimitive** punya `mScreenLayout`, `mVirtualScrW`, `mVirtualScrH` (+0x18, +0x1c, +0x20). Belum ditelusuri.

**Menu.** Latar 3D menu (scene texture `ui\scene\scene_tex`) mengikuti ukuran render dengan `--menu-res`. Aspek
kameranya ikut ukuran scene texture itu. Tanpa `--menu-res` latar menu tetap 1920x1080 16:9, lalu ditarik.

**Film.** Target film menu (`movie\RenderTargetTexture`) dibuat app di `gameRenderSize`. Film 16:9 di target lebar
kemungkinan ditarik. Lihat bagian 12.

## 4. Yang bisa rusak di ukuran non-16:9

| Bagian | Risiko | Kenapa |
|---|---|---|
| Motion blur | Rendah | Ubin 20 px. 1060x480 = 53x24 ubin utuh. Ringan mematikannya |
| DOF, bokeh, bloom, god rays | Rendah | Pass layar penuh di ukuran render. Ringan mematikannya |
| Tekstur render target (.rtex) | Rendah | Loader menyesuaikan ke layar (`0xd51700`); perbaikan mip <540p ikut otomatis |
| Scene texture menu | Rendah | Perlu `--menu-res` (semua preset sudah memakainya) |
| Film (menu, cutscene video) | Sedang | Film 16:9 di target lebar bisa ditarik 1,24x |
| HUD tetap (gauge, peta, skor) | Diukur | Tanpa perbaikan 1,24x lebih lebar; `--gui-uniform` memperbaikinya, tetap di pojok |
| HUD dunia (nama, bar HP) | Rendah-sedang | Posisi benar; bentuk ikut mode skala lapisannya |
| Menu tanpa jangkar | Diukur | Dengan `--gui-uniform` tertinggal di area 16:9 kiri (layar persiapan, menu utama) |
| Scissor UI | Sedang | Belum ditelusuri. Daftar yang menggulir bisa terpotong |
| Fade dan kilat layar penuh (ulti) | Sedang | Bila digambar sebagai quad 1920x1080 dengan skala seragam, sisi tidak tertutup |
| Kamera event `mFovType` | Sedang | Vert- tanpa patch (bagian 2) |
| Fungsi sRender di modul | Rendah | Ukuran di luar tabel krixsan: 3 fungsi init jalan di FEX sekali saat start (sama seperti 270p) |

## 5. Prior art

**Lokal (terverifikasi):**

- **Port PC krixsan** (`Basara-4-Sumeragi-Native-PC`):
  - `basara.ini` punya `aspect_ratio=16:9`, tapi tidak dibaca kode mana pun.
  - `docs/BASARA4_PROJECT_STATUS.md` menyebut `scripts/ultrawide_*.py` "ada tapi belum diintegrasikan". Skrip itu
    tidak ada di repo.
  - `bbport_settings.h` mendeklarasikan toggle ultrawide tanpa jalur yang menerapkannya
    (fitur-tambahan-2026-12-08.md §6).
- **Port Razz** (`razz-basara4`):
  - `movie_bars.h`, `spartanport_graphics.h` (ukuran 2560x1080, 3440x1440 ...) dan `tests/test_ultrawide_tool.py`
    berasal dari port God of War III (SpartanPort). Mod Ultrawide #202 dan "function 0x56fc60" milik GoW III.
  - `tools/make_ultrawide_patch.py` tidak ada di repo. Commit `1d29eee` menghapus tes SpartanPort yang tidak pernah
    jalan untuk Basara.
  - Pelajaran yang bisa dipakai: di GoW III film digambar 16:9 di tengah dan sisanya tidak dibersihkan, jadi
    presenter menggambar bar hitam saat film jalan.
- **Utage** (`U3Wii-Android`): bagian 10.

**Web (riset subagen 2026-12-08; agy ditolak classifier izin, jadi dipakai fallback Claude):**

- **Untuk Basara sendiri tidak ada** patch ultrawide, aspek atau FOV:
  - GoldHEN Patch Repository: 105 file XML, tidak ada CUSA01159/CUSA01104/Sanada. Entri MT Framework PS4 (DDDA,
    RE HD, RE0) hanya "60 FPS".
  - GoldHEN Cheat Repository `CUSA01159_01.02.json`: hanya cheat uang/koin/poin.
  - shadPS4 `ps4_cheats`: tidak ada. Database patch RPCS3: Sumeragi BLJM61248 hanya "Unlock FPS".
  - Repo krixsan dan razzconnect: tidak ada fitur atau issue ultrawide. Issue razzconnect #23 mencatat proyeksi mode
    2 pemain: `P00=1,04964`, `P11=3,73205` = FOV vertikal 30° dengan aspek dari viewport 1920x540. Ini cocok dengan
    temuan bagian 2: aspek dari viewport, bukan konstanta.
    https://github.com/razzconnect/basara4-native-pc/issues/23
- **Game MT Framework lain** (RE5, RE6, RE Revelations, DDDA, DMC4, MH4U):
  - Banyak yang sudah Hor+ sendiri: semua proyeksi lewat satu fungsi (near, far, FOV vertikal, aspek).
    https://github.com/ThirteenAG/WidescreenFixesPack
  - RE6 dan RE Revelations punya opsi sRender "Aspect" (4:3/16:9/16:10). Fix memaksanya ke `DEFAULT`
    (Lyall RERevFix menimpa string "16:9"). Di B4S enum yang sama ada di sRender `+0xf4` (`DEFAULT` = 0, `16:9` = 2;
    init sRender menulis 2 di `0xdbc371`). Belum ditemukan pembacanya di B4S; uji HP yang menentukan.
    https://github.com/Lyall/RERevFix
  - HUD: fix memusatkan kotak 16:9 atau menjangkar elemen ke tepi.
  - Kerusakan yang dikenal: near plane (RE5/RE6 memperkecilnya), film grain berukuran 720p, FMV ditarik atau
    menempel kiri, DOF DDDA rusak, "area peta yang dimuat tetap 16:9" (DDDA), model hilang di FOV tinggi (RE5).
  - `uMotionCamera` RE5 punya flag FOV horizontal (+0x104) yang mengalikan matriks dengan aspek. Sama dengan
    `mFovType` B4S.
  - **MH4U decomp (3DS)** paling mirip dengan temuan ini: layout uCamera sama urutannya, `sCamera::update` menimpa
    `mAspect` dari region viewport, `mFovType == 1` → Vert-, culling dibangun dari proyeksi.
    https://github.com/CompaLarios18/MH4UltimateDC/blob/main/docs/research/widescreen.md
  - Layout DMC4 (dmc4_hook) dan MHW (SharpPluginLoader) juga sama urutannya (Far, Near, Aspect, Fov, Pos, Up, Target).
- **Emulator:** Dolphin (widescreen hack mengalikan `m[0]` proyeksi perspektif, dihitung ulang tiap frame dari ukuran
  jendela; UI 2D ikut ditarik), RPCS3 dan PCSX2 (patch per game + "stretch"), yuzu/Eden (hanya memasang gambar jadi;
  21:9 butuh mod per game), PPSSPP (pengaturan terpisah landscape/portrait, cocok untuk foldable). shadPS4 upstream
  hanya `FitImage` dengan bar. Fork Android shadPS4: tidak ditemukan apa-apa.
- **Tidak bisa dibuka:** wiki dan forum RPCS3 (403), halaman DMC4SE 21:9 di PCGamingWiki, `github.com/illusion0001`.

## 6. Rencana HUD dan menu

Pilihan (urut dari yang paling murah):

Hasil uji (bagian 12) menentukan urutannya:

1. **HUD apa adanya dari game** (patch krixsan saja). Game menggambar HUD ke frame lebar. Tanpa pass tambahan.
   Semua elemen ke tepi, tapi **semua 2D melebar 1,24x** (teks dan ikon gemuk). Ini cadangan, bukan target.
2. **Perbaikan per mode atau per elemen** bila ada elemen yang ditarik atau salah tempat. Tetap satu pass.
   - Mode: `--gui-uniform` mengisi mode 3 dan 4 dengan `min(sx, sy)` (byte yang sama panjang dengan unclamp krixsan
     di `0xaea909`). Di 16:9 hasilnya identik. Di layar lebar bentuk tetap dan jangkar ke pojok.
   - Proyeksi HUD dunia ikut: lebar ruang desain `1080 × W/H` (2385 di 1060x480), bukan 1920, supaya nama dan bar HP
     musuh tetap di atas pemiliknya dengan skala seragam.
   - **Terbukti di HP:** HUD battle (gauge kiri-bawah, minimap kanan-atas) benar. Layar persiapan dan menu utama
     tidak: panel kanan dan bar bawah tetap di posisi 16:9 dari kiri, sisi kanan kosong.
   - **Langkah berikutnya (RE):** posisi akar layout yang tidak berjangkar dikali `sx` (melebar), ukurannya tetap
     seragam. Caranya: di `0xc28d8b` skala baris matriks tetap seragam, tapi translasi instance akar memakai `sx`.
     Elemen berjangkar tidak berubah karena posisinya relatif ke jangkar. Mirip fix RE5/RE6 (elemen sepertiga
     kiri/kanan pindah ke tepi). Alternatif per file: tambah `Alignment` di data `.gui` (mod file, bukan patch eboot).
3. **HUD proporsional 16:9 di tengah** (seperti "HUD Proporsional" Utage): **tidak disarankan**. Di B4S tidak
   butuh pass terpisah (cukup geser translasi GUI), tapi semua 2D layar penuh (fade, kilat ulti, sapuan tinta di
   layar persiapan, goresan pergantian cutscene) lalu hanya menutup kotak 16:9. Itu persis kedip sisi Utage.

**Rekomendasi:** pilihan 2. Satu pass, 2D yang dimaksud layar penuh tetap layar penuh (mode tarik tidak diubah),
HUD battle di pojok, menu menyebar ke lebar layar setelah patch posisi akar.
Menu di app (PauseMenu, Pengaturan) tidak terpengaruh.

## 7. Presenter dan sisi Android

**Hari ini:** `GameActivity.applyDisplayResolution` (mode "game", bawaan) memberi surface ukuran game
(`setFixedSize`) di view berbentuk game yang di tengah. Bar hitam datang dari **layout view**, bukan dari presenter.
`FitImage` di presenter hanya menambah bar bila bentuk frame dan swapchain beda.

**Dengan layar lebar:**

- App memilih ukuran render: `H` dari preset (480, 540, 360, 720), `W = bulatkan_ke_20(H × lebar layar / tinggi
  layar)`. Poco X6, H 480: 480 × 2,223 = 1067 → **1060** (2,208:1, beda 0,7 % dari layar: bar 9 px tiap sisi).
- `gameRenderSize` mengembalikan ukuran itu. View lalu ≈ layar penuh, surface = ukuran frame, blit 1:1.
  Presenter tidak perlu diubah. Tidak menyentuh pekerjaan agen flicker di `vk_presenter.cpp`/`vk_swapchain.cpp`.
- Target film menu (`prepareMenuTargetMod`) ikut ukuran baru.
- **Kontrol sentuh:** overlay sudah layar penuh. Sekarang ia di atas gambar game, bukan di atas bar hitam.
  Opasitas yang ada cukup. Layout editor tidak berubah.
- **Menu dalam game (≡):** jendela Android di atas game. Tidak terpengaruh.
- **Kamera depan (cutout):** game memakai `shortEdges`. Gambar sampai ke lubang kamera. HUD yang menempel di tepi
  bisa tertutup lubang. Bila terjadi: opsi "area aman" yang mengurangi W sedikit (bar tipis di satu sisi).
- **Tablet 16:9 / 16:10 / 4:3:** aspek layar ≤ 16:9 → pakai ukuran 16:9 preset (fitur mati otomatis). Lebih sempit
  dari 16:9 akan memotong sisi (Hor-), jadi jangan.
- **Foldable:** ukuran render dikunci saat sRender init (sekali per start). Activity `resizeableActivity=false`.
  Saat dilipat/dibuka, Android memakai size-compat dan presenter memberi bar. Ukuran baru berlaku saat game start lagi.
  Layar dalam (≈1,2:1) → 16:9 dengan bar. Layar luar (≈21-23:9) → lebar.

## 8. Biaya (perkiraan, lalu angka uji HP)

Piksel: 20:9 di tinggi yang sama = **+23-25 %**.

| Preset | Sekarang | Lebar (X6) | Piksel |
|---|---|---|---|
| Super Ringan | 640x360 | 800x360 | +25 % |
| Ringan | 860x480 | 1060x480 | +23 % |
| Seimbang / Kualitas | 960x540 | 1200x540 | +25 % |
| Tinggi | 1280x720 | 1600x720 | +25 % |

**GPU** (profil Ringan `20261207-d24-ringan`: 22,3 ms GPU sibuk dari 33,4 ms frame):

- Pass scene 860x480: 12,5 ms, 55-80 % ikut piksel → +1,6..2,3 ms.
- Pass layar penuh: 7,0 ms, 85-100 % ikut piksel → +1,4..1,6 ms.
- Presenter: +0,1 ms. Bayangan 512² tidak berubah.
- **Ringan lebar: ≈ +3..4 ms → ~25,5-26,5 ms GPU.** Masih di bawah 33,3 ms: 30 fps bisa bertahan.
- **Kualitas lebar:** sudah GPU-bound di 26-28 fps. +25 % piksel → **~22-24 fps** (perkiraan). Tidak disarankan di X6.

**Draw dan CPU:** FOV horizontal +18 % sudut (65,8° → 77,6°), lebar yang terlihat +24 %. Battle penuh prajurit:
perkiraan +10-20 % draw. Thread perintah GPU ~16 µs/draw × ~1.200 draw → **+2..4 ms CPU** di thread itu.

**Diukur (bagian 12):** draw **1.205 → 1.420 per frame (+18 %)** di awal battle Osaka. Pada 15 µs/draw itu
**+3,2 ms** di thread perintah GPU per frame. Di uji ini HP hangat (big core 1,5 GHz): 19,2-19,8 µs/draw, ~27,7 ms per
frame di thread itu, idle 1-14 %. Jadi di X6 yang hangat thread perintah GPU sudah dekat batas 33,3 ms. Ini batas
pertama, bukan piksel.

**Usulan preset:**

- **Ringan:** pilihan pertama untuk layar lebar di X6 (29-29,5 fps hangat; A/B dingin masih perlu).
- **Super Ringan:** pilihan, untuk HP lemah yang GPU-bound (piksel +25 % dari dasar yang kecil).
- **Seimbang:** pilihan dengan peringatan "bisa turun di bawah 30".
- **Kualitas dan Tinggi:** hanya untuk HP kuat (Adreno 730+ / 8 Gen 1 ke atas), mati di X6.
- Semua: **mati bawaan** sampai A/B dingin dan inventaris HUD selesai. HP CPU-bound (Helio G99, semua di FEX) rugi
  paling banyak dari +18 % draw.

## 9. Risiko

- **HUD:** tanpa perbaikan semua 2D melebar 1,24x (diukur). Dengan `--gui-uniform` menu tanpa jangkar tertinggal
  di posisi 16:9 (diukur). Nama/bar HP musuh dengan lebar desain 2385 belum dilihat.
- **FEX per frame:** `--gui-uniform` dan `--hor-plus-motion-camera` mengubah `0xaea780`, `0x1d8bc0`, `0xb394e0`.
  Tanpa varian modul ketiganya jalan di FEX tiap frame. Hitch ≥ 50 ms naik dari 11,5 ke 32,6/menit di uji (bisa juga
  panas). Rilis butuh lift baru di rn4qsla.
  - **Update malam (agent WIDEFEX, [widescreen-fex-2026-12-08.md](widescreen-fex-2026-12-08.md)):** byte kode layer sama
    untuk semua ukuran. Modul `build/recomp-wide` punya varian untuk ketiganya, native di semua ukuran yang dicek. APK
    perlu membawa modul itu. Uji HP belum.
- **Thread perintah GPU:** +18 % draw = +3 ms/frame. Di X6 hangat thread itu sudah 80-99 % sibuk.
- **Film:** film 16:9 ditarik di target lebar.
- **Cutscene `uMotionCamera`:** Vert- tanpa patch; patch-nya di bawah FEX sampai modul punya varian.
- **Scissor GUI dan efek layar penuh:** belum ditelusuri sampai data.
- **Pop-in tepi:** kecil, karena culling ikut proyeksi. Tapi efek dengan jarak cull sendiri dan AI/spawn yang
  memakai sudut pandang sendiri belum diperiksa.
- **Biaya:** +23-25 % piksel dan lebih banyak draw. Kualitas di X6 turun di bawah 30.
- **Modul:** ukuran di luar tabel krixsan: 3 fungsi init di FEX (sekali). Aman, sama dengan 270p.
- **Lubang kamera** menutupi bagian gambar/HUD di satu sisi.

## 10. Pelajaran dari Utage (`U3Wii-Android`, CHANGELOG 1.0.7-1.0.8, README)

- **Yang dikirim Utage:** "Penuhi Layar" + "Widescreen 3D" menyala bawaan (kecuali preset Low-End).
  "HUD Proporsional (Eksperimental)" **mati** bawaan.
- **HUD proporsional bermasalah:** kedip di kiri-kanan saat ulti, Mode Basara dan cutscene; goresan kuas pergantian
  cutscene tertinggal di sisi. Perbaikannya: latar sampai ke tepi, warna ulti tetap di area 16:9. Merender area
  sisi juga lebih mahal dari render utama.
  - **Untuk B4S:** game sendiri menggambar seluruh frame lebar dalam satu pass. Tidak ada area sisi terpisah. Fade dan
    efek ulti digambar game ke frame yang sama. Jangan buat HUD proporsional terpisah. Kalau ada elemen yang
    salah, perbaiki elemennya (bagian 6, pilihan 2).
- **Kamera harus dilebarkan satu per satu di Utage** (persiapan, cutscene, battle), kalau tidak karakter tampak lebar.
  - **Untuk B4S:** aspek dihitung di satu tempat (sCamera) untuk semua kamera. Pengecualiannya satu: `uMotionCamera`
    `mFovType` (Vert-, bukan lebar). Tetap uji layar persiapan, cutscene, battle, menu satu per satu.
- **Musuh di ujung kiri-kanan muncul telat di Utage**, karena game hanya memperhatikan pandangan 16:9-nya.
  - **Untuk B4S:** game tahu pandangannya lebar. Frustum culling dari proyeksi lebar. Tetap cek di HP.
- **Biaya di Utage:** 46-53 fps di battle ramai dengan Widescreen 3D di Poco X6, 55-60 tanpa (~-15 %). Pengecekan
  tepi layar Widescreen 3D memakan CPU thread grafis (68 % → 50 % setelah dioptimalkan di 1.0.8).
  - **Untuk B4S:** tidak ada pengecekan tepi tambahan di renderer. Biayanya piksel dan draw tambahan (bagian 8).

## 11. Rencana implementasi bertahap

1. **make_patches (selesai, prototipe):** `--resolution WxH`, `--gui-uniform`, `--hor-plus-motion-camera`.
2. **Uji HP prototipe (selesai, bagian 12):** 3D benar, HUD battle benar dengan `--gui-uniform`, menu belum.
3. **RE posisi akar GUI** (offline): di `0xc28d8b`/`0xc288cc` cari translasi instance akar yang `Alignment = 0`.
   Patch: translasi x akar memakai `sx`, skala tetap seragam. Uji: layar persiapan (panel kanan ke tepi kanan),
   menu utama (kolom menu di tengah atau menyebar), pemilihan karakter, pause.
   - Tes: screenshot di 1060x480 dan di 860x480 (16:9 harus identik byte demi byte dengan Ringan lama).
4. **Inventaris layar:** battle (nama/bar HP musuh, lock-on, angka hit, misi, peta), ulti dan Mode Basara (fade layar
   penuh harus menutup selebar layar), pause, story (dialog, potret), hasil, galeri, toko, setelan, kredit.
   Catat elemen yang melebar, terpotong atau salah tempat. Scissor daftar gulir.
5. **Film:** film menu (`fr-bg_00`, `cs-bg_00`), opening `op_01.mp4`, cutscene video. Bila ditarik 1,24x: target film
   tetap 16:9 di tengah frame, atau presenter memberi bar saat film jalan (seperti `movie_bars.h` Razz; urusan agen
   presenter, jangan disentuh dari sini).
6. **Cutscene in-engine:** uji `--hor-plus-motion-camera` di cutscene story (evm/evf): kepala tidak terpotong, tidak
   ada zoom. Bandingkan dengan file tanpa switch itu.
7. **Modul** (saat rn4qsla kembali): lift varian `0xaea780`, `0x1d8bc0`, `0xb394e0` dan tiga fungsi init sRender
   dengan file lebar, supaya tidak ada yang di FEX tiap frame. `check_patches.py --module` harus bersih.
   **Selesai untuk ketiga fungsi per frame** (widescreen-fex-2026-12-08.md). Init sRender tetap di FEX sekali saat
   start: tidak ada modul yang bisa memuat semua ukuran.
8. **App** (perubahan kecil, belum dibuat):
   - layer patch "lebar" yang dibuat app saat start: 8 tulisan ukuran render (`0xdbc322`, `0xdbc32d`, `0xdbc362`,
     `0xdbcbeb`, `0xdbd21d`, `0xdbd227`, `0xdbd28a`, `0xdbd294`) + byte `--gui-uniform` + konstanta lebar desain
     HUD, di atas file preset, lewat `patchLayers`/`installPatchFile` yang sudah ada;
   - `W = bulatkan_ke_20(H × lebar/tinggi layar)`, `H` dari preset; `gameRenderSize` = ukuran itu (view dan target
     film menu ikut);
   - saklar "Layar lebar (Hor+)" di Pengaturan › Grafis, mati bawaan, otomatis mati bila layar ≤ 16:9;
   - `B4S_WIDE=0|1` di env.txt untuk tes tanpa layar.
9. **Ukur:** `battle_bench.sh` A/B di HP dingin (Ringan vs Ringan lebar, Super Ringan vs lebar), dua putaran,
   urutan dibalik, `SYSSTAT=1`. Ambang: Ringan lebar ≥ 29,5 fps rata-rata, terendah ≥ 25. Juga `BB_GPU_PROFILE=2`
   untuk ms GPU per pass.
10. **Tester:** HP 19,5:9, 20:9, 21:9 (lubang kamera di kiri dan di tengah), tablet 16:10, satu foldable.

## 12. Prototipe dan hasil uji HP (Poco X6, 2026-12-08 13:33-13:48, dev45)

**Cara uji tanpa build APK baru.** App belum tahu ukuran lebar (`gameRenderSize` membaca nama file). Jadi:

- File uji ditaruh di nama file Ringan di HP (`/sdcard/B4S/boot/patches-480p-shadow512-mobile-max.bin`; aslinya
  dibackup lalu dikembalikan, dicek byte demi byte).
- `B4S_PRESET=ringan B4S_DISPLAY=540`: surface 1200x540 layar penuh. Presenter memasang frame 1060x480 ke 1192x540
  (bar 4 px tiap sisi), compositor menskalakan ke 2712x1220 rata.
- `battle_bench.sh` disalin ke scratchpad dengan cek template menu dimatikan (template 16:9 tidak cocok menu
  lebar). Rute, pengukuran dan screenshot sama.
- env.txt kembali `# default settings`. Lock dilepas 13:48.

**File:**

| Run | File | Isi |
|---|---|---|
| `ws1060-ringan` | `build/widescreen/patches-1060x480-ringan.bin` (40 tulisan) | Ringan persis, ukuran 1060x480 |
| `ws1060-ringan-gui` | `build/widescreen/patches-1060x480-ringan-gui.bin` (44 tulisan) | + `--gui-uniform` + `--hor-plus-motion-camera` |

Perintah (Ringan = switch CHECKLIST.md):

```sh
R="--shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res \
   --effect-volume medium --effect-cull-max 6000 --no-stage-fog --model-lod-scale 0.7 --actor-lod-scale 0.7"
python -I tools/bbprobe/make_patches.py $G build/widescreen/patches-1060x480-ringan.bin --resolution 1060x480 $R
python -I tools/bbprobe/make_patches.py $G build/widescreen/patches-1060x480-ringan-gui.bin --resolution 1060x480 $R \
    --gui-uniform --hor-plus-motion-camera
```

`make_patches` dengan `--resolution 480p` tetap menghasilkan file Ringan yang dibundel, byte demi byte.

**Hasil:**

| | Ringan 16:9 (s37/rel, 12-07) | `ws1060-ringan` | `ws1060-ringan-gui` |
|---|---|---|---|
| fps (rata-rata) | 29,5-30,0 | 29,5 | 29,0 |
| terendah | 14,9-23,7 | 22,9 | 18,7 |
| draw/frame | 1.205 | 1.421 | 1.419 |
| µs/draw thread GPU | 13,9-15,8 | 19,2-19,8 | 19,3-19,7 |
| big core | 2.400 MHz | **1.498 MHz** (hangat, 45 °C) | **1.498 MHz** (45 °C) |
| hitch ≥ 50 ms | - | 11,5/menit | 32,6/menit |

- **Bukan A/B bersih.** HP dipakai owner tepat sebelumnya dan masih hangat. Pembandingnya run lama di HP dingin.
- `ws1060-ringan-gui` menjalankan 3 fungsi lagi di FEX tiap frame (`0x1d8bc0`, `0xaea780`, `0xb394e0`). Hitch yang
  lebih banyak mungkin dari situ, mungkin dari panas. Rilis butuh varian modul untuk ketiganya.

**Yang terlihat** (`build/phone-logs/ws1060-ringan*/{menu,prep,battle}.png`):

- **3D:** penuh selebar layar, tidak gepeng. Jembatan, karakter, langit sama bentuknya dengan 16:9, hanya lebih
  luas di kiri-kanan. Pop-in di tepi belum bisa dinilai: bench berdiri diam di awal battle.
- **HUD tanpa perbaikan** (`ws1060-ringan`): gauge kiri-bawah dan minimap kanan-atas menempel di pojok, tapi
  melebar. Ukuran tanda merah minimap: lebar/tinggi **1,137** vs **0,91** di 16:9 (×1,25).
- **HUD dengan `--gui-uniform`:** rasio minimap **0,916** (sama dengan 16:9), tetap di pojok kanan-atas (jarak tepi
  180 px vs 182 px di 16:9). Gauge kiri-bawah kecil dan bulat.
- **Layar persiapan:**
  - tanpa perbaikan: menu kiri di tepi kiri, panel kanan di tepi kanan, bar bawah selebar layar; semua teks 1,24x
    lebih lebar;
  - dengan `--gui-uniform`: menu kiri benar, tapi panel kanan, potret teman dan bar bawah berhenti di posisi 16:9
    (x ≈ 1.085 dari 1.356 di gambar setengah ukuran). Sisi kanan kosong.
- **Menu utama:** latar 3D (nebula) penuh selebar layar dan tidak gepeng (`--menu-res`). Teks menu: tanpa perbaikan
  melebar dan menyebar ke kanan; dengan `--gui-uniform` proporsional tapi bergeser ke kiri (alignment kiri-atas).
- **Belum diuji:** nama dan bar HP musuh di atas pemiliknya (tidak tampak di screenshot), lock-on, ulti dan fade
  layar penuh, cutscene (`--hor-plus-motion-camera`), film menu/karakter select, menu pause, layar hasil,
  kontrol sentuh (tidak tampil di run ini).

**Kesimpulan prototipe:** inti Hor+ terbukti (satu patch ukuran, tanpa patch kamera, culling ikut). HUD battle
bisa benar dengan `--gui-uniform`. Menu yang tidak berjangkar butuh satu patch lagi (posisi akar memakai `sx`).

## 13. File

- `tools/bbprobe/make_patches.py` (opt-in, tidak mengubah file preset yang ada; `--resolution 480p` tetap menghasilkan
  file Ringan yang dibundel byte demi byte):
  - `--resolution WxH`: ukuran bebas, dibulatkan ke ubin 20 px;
  - `--gui-uniform`: mode GUI 3/4 seragam (`0xaea909`) + lebar desain proyeksi HUD `1080 × W/H` (konstanta di
    `0x1063e4c`, dibaca dari `0x1d8f57`);
  - `--hor-plus-motion-camera`: blok `0xb3954c` + 16/9 di `0x1063e48`.
- `build/widescreen/` (tidak di git):
  - `patches-1060x480-ringan.bin`: Ringan di 1060x480 (40 tulisan, diuji `ws1060-ringan`);
  - `patches-1060x480-ringan-gui.bin`: + `--gui-uniform` + `--hor-plus-motion-camera` (44 tulisan, diuji
    `ws1060-ringan-gui`);
  - `patches-1060x480-ringan-hp.bin`: Ringan + blok kamera saja (42 tulisan, belum diuji);
  - `patches-1060x480-only.bin`: ukuran + `--menu-res` + blok kamera (20 tulisan, belum diuji).
- Log dan screenshot: `build/phone-logs/ws1060-ringan/`, `build/phone-logs/ws1060-ringan-gui/`.
- Alat RE sekali pakai (disassembler capstone, xref, pembaca `.arc`/`.gui`) ada di scratchpad sesi, tidak di repo.

## 14. Menu di tengah layar (2026-12-09, agent WIDEMENU)

**Laporan owner** (POCO X6, 1.1.0, Ringan + Layar lebar = 1060x480, `build/phone-logs/20261209-normal-poco-user/`):
judul dan pilih karakter tersusun di area 16:9 kiri (logo di x ≈ 800 dari 2000); seni karakter terpotong tegak di
x ≈ 1600 dari 2000; HUD battle benar. Owner ingin menu di tengah.

### 14.1 Penyebabnya: menu memakai jangkar LeftTop, bukan "tanpa jangkar" (terverifikasi di data)

Bagian 3 menulis bahwa menu (`charasele*`, `settei`, `weplist`, ...) tidak berjangkar. Itu keliru. Dibaca ulang dari
91 file `.gui` di `rom/ui/*.arc` (parameter instance: `Alignment` enum, `ResolutionAdjust` enum; pohon instance
dari record 0x38 B: +0x8 saudara berikutnya, +0xc anak pertama; float di blob header +0x180):

| Kelompok | Akar | Contoh |
|---|---|---|
| Menu layar penuh | satu akar `n_LeftTop`, **Alignment 1 (LeftTop)**, ResolutionAdjust 3; seluruh desain 1280x720 di bawahnya | `title`, `titlemenu`, `charasele00/01`, `kassen_menu`, `stage_sel_free`, `menu_bg`, `button`, `settei`, `weplist`, `pllist`, `arts`, `lvup`, `result_general`, `result_dead`, `gallery_*`, `idrama00/02`; di battle juga `nagure` (banner tengah) dan `cannon` (gauge meriam, dekat gauge pemain) |
| Dialog, pause, banner | `n_CenterCenter`, Alignment 5 (CenterCenter) | `pause`, `pause2`, `window00`, `plparam`, `wepparam`, `money`, `mission`, `win00`, `capcom`, ... |
| HUD battle `hud00` | `n_LeftBottom` (gauge pemain), `n_EmGauge` (gauge jenderal), `n_RightBottom` (koban, kill), `n_CenterCenter`: **Alignment 0**; plus `n_LeftTop` (banner `OtokoSet` di tengah desain) dan `n_LeftTop00` (ikon `Seal`/`Chyouhan` di sebelah gauge): LeftTop | |
| Minimap | `RightTop`, Alignment 3 | `icon` |

Kode (bagian 3): titik jangkar dihitung `0xaec2d0` (rdi = unit uGUI, rsi = persegi layar l/t/r/b), disimpan di
unit +0x1d0 + 8 × Alignment; `0xc288f8` memakainya untuk instance ber-Alignment, instance Alignment 0 mengambil posisi
induknya. LeftTop = pojok kiri-atas layar. Dengan skala seragam `--gui-uniform` (sy di layar lebar) desain 1280 lebar
menempati x = 0 .. H × 16/9: area 16:9 kiri. Itu yang terlihat di `s5-title-left.jpg` dan `s3-charselect-left.jpg`.

Jadi aturan "beri offset ke yang tidak berjangkar" justru salah dua arah: menu berjangkar LeftTop, sedangkan gauge
battle (yang harus tetap di pojok kiri) tidak berjangkar.

### 14.2 Perubahan: `--gui-center` (kode `0xaec2d0` ditulis ulang di tempat)

- Sembilan titik jangkar dihitung dengan operasi float yang sama seperti aslinya. Hanya x **LeftTop** yang bergeser:
  `x = L + dx`, `dx = max(0, (W − H × w / h) / 2)`, `w × h` = ukuran acuan layout (rGUI +0x80/+0x84, 1920x1080).
  Hasilnya tepi kiri layout 16:9 yang ditaruh di tengah layar. Di 1060x480: dx = 103,3 px render (≈ 263 px layar
  POCO X6). Di 16:9 atau lebih sempit dx = 0.
- **HUD battle tidak berubah:** unit `uGUIHud` (hud00, vtable `0x135b3b0`) dan `uGUICannonGauge` (cannon, vtable
  `0x1356030`) dikecualikan lewat vtable-nya, karena LeftTop mereka juga memegang ikon di sebelah gauge kiri. Gauge,
  gauge jenderal, minimap, koban/kill tidak memakai LeftTop, jadi juga tidak berubah. Akibatnya kotak dialog battle
  (`SerihuM`, LeftTop di dalam hud00) dan banner `OtokoSet` tetap di posisi 1.1.0 (agak ke kiri di layar lebar); kalau
  perlu, itu butuh aturan per instance (langkah berikutnya, bukan di sini).
- Fungsi baru 311 B + 0xcc sampai 0x150 B (jump table lama di `0xaec420` tidak disentuh; hash modul mencakup 372 B).
  Tanpa gua, tanpa konstanta per ukuran: byte sama untuk semua HP. `0xaec2d0` hanya jalan saat persegi layar layout
  berubah (`0xaea862` membandingkan dengan cache +0x1c0), jadi praktis sekali per layout.
- Ikut berpindah ke tengah (bagian dari layout LeftTop yang sama): `nagure` (banner), `idrama00/02` (dialog cut-in),
  sentuhan "Mouse Reaction" (uji kena memakai matriks instance yang sama). Touchpad PS4 tetap tombol
  (`runtime_pad.c` mengisi titik tetap, tidak dipetakan ke ruang GUI).
- **Seni karakter terpotong di x ≈ 1600** (`s3`): bukan scissor. Itu instance `SelectChara` (animasi gambar penuh
  1280x720 di (640,360) di bawah `n_LeftTop` `charasele00`); tepi kanannya tepi layout 16:9. Setelah centring ikut ke
  tengah: tepi kanan di `W − dx`, di luarnya latar. Itu yang diterima (bar latar di kedua sisi).
- **Latar:** latar menu 3D (scene texture, `--menu-res`) dan film tetap selebar layar. Gambar latar yang sendiri bagian
  layout LeftTop 16:9 (misalnya `menu_bg` tinta kiri di layar persiapan, `Blackboard` judul) sekarang di tengah, dengan
  latar 3D di kedua sisi (dulu hanya di kanan).
- Tidak diubah: `stage_sel_ps4` / `stage_sel_jpnmap` / `titlmotif` (akar `n_CenterCenter` Alignment 0 tanpa
  ResolutionAdjust; posisinya mungkin diatur kode atau layout induk). Lihat uji HP.

**Uji di PC** (`tools/bbprobe/gui_center_test.c`, x86-64 Linux di rn4qsla, image v1.02 asli vs layer 1060x480):
12 dari 12 kasus lulus. Semua titik bit-demi-bit sama dengan aslinya kecuali x LeftTop; 1060x480 → 103,333,
1200x540 → 120, 1560x720 → 140, 800x360 → 80, 860x480 → 3,333, persegi bergeser (10,20) → 113,333, acuan 1280x720
→ 103,333; 1920x1080, 4:3, tanpa acuan, `uGUIHud`, `uGUICannonGauge` → tetap di tepi.

### 14.3 Layer "Layar lebar" dan modul

- Layer dibuat app (`AppFiles.widePatch`), bukan file di `app/src/main/assets/boot`: sekarang **14 tulisan, 719 B**
  (dulu 13, 367 B). `make_patches.py --wide-layer` sama byte demi byte (`tools/app/check_wide_layer.py`, 6 ukuran).
  Yang tergantung ukuran tetap hanya 8 tulisan ukuran render + float lebar desain HUD.
- File preset yang dibundel tidak berubah (Kualitas, Seimbang dibuat ulang byte demi byte; `patches-litehud.bin` juga,
  dicek tidak tumpang tindih dengan layer baru).
- **Modul:** `0xaec2d0` dipanggil langsung oleh lift `0xaea780` (3 B/BL: asli + 2 varian). Modul tanpa varian
  `0xaec2d0` (1.0, 1.0.1/1.1.0 `838971e3`) memanggil lift lama: menu tetap di kiri, tidak ada yang rusak
  (`check_wide_layer.py --module` dengan modul lama: `NOT NATIVE 0xaec2d0`, `build/recomp-widemenu/check_wide_layer-old-module.txt`).

**Modul baru** `build/recomp-widemenu/librecomp.so` (tidak di git, turunan game):

| | |
|---|---|
| Ukuran | 111.822.480 B (unstripped 113.587.840) |
| md5 | `b88dc4ce1224fb1b1453d7bb836b92b2` |
| SHA-256 | `af64190e8872c3cf084e2b9aa27617c1e4f6931549e72dd6c8b531a523ade55b` |
| Varian | 95 = 94 varian `838971e3` + `g_aec2d0_p94995ff8` (hash 372 B dari `0xaec2d0`) |
| Chunk | 176 dari 177 identik dengan `~/ag/widefex`; `chunk_093.c` beda: lift `0xaea780` sekarang memanggil `0xaec2d0` lewat `b4s_recomp_call` (aturan varian), begitu juga dua varian `0xaea780` |

- Cara build (rn4qsla, `~/ag/widemenu`, skrip `build/recomp-widemenu/widemenu_build.sh`, kunci `measure.lock` +
  `b4s-ps4.buildlock` 21:57-21:58): `lift.py` src8 dengan semua input lift `widefex` + 6 file `+widecode` baru
  (`check_wide_layer.py --lift-inputs`), `--loader-variants`; objek dipakai ulang dari `~/ag/widefex` (lift 50 s,
  compile 11 s: `chunk_093` + 37 file `var_*` bergeser nomor + `table.c`). `check_patches --module`: file bundel,
  input lama dan input baru semua OK.
- `check_wide_layer.py --layered --module` (7 ukuran, 18 file berlapis seperti dimuat app, + file bundel): **OK**;
  `0x1d8bc0`, `0xaea780`, `0xb394e0` dan `0xaec2d0` native di semua file berlapis
  (`build/recomp-widemenu/check_wide_layer.txt`).
- Varian lift `g_aec2d0_p94995ff8` diperiksa: tanpa `b4s_recomp_call`, lea vtable jadi `B4S_IMG(0x135b3b0)`, vmaxss
  `x > y ? x : y` (sama dengan x86).
- **Rilis:** APK perlu membawa modul ini (`build/app-native/jniLibs/arm64-v8a/librecomp.so`, atau `build_apk.ps1
  -Recomp`). libmain tidak berubah (tetap `3e42cd31`).

**File yang dimuat app di POCO X6** (preset + layer + cheats + litehud, `check_wide_layer.py --layered`; di HP dibuat
app sendiri, tidak dibundel):

| Preset | Ukuran lebar | File | B | SHA-256 |
|---|---|---|---|---|
| Kualitas | 1200x540 | `patches-540p-shadow512+wide-1200x540+cheats+litehud.bin` | 2.449 | `ac73ea28b9d36080…` |
| Seimbang | 1200x540 | `patches-540p-shadow512-mobile+wide-1200x540+cheats+litehud.bin` | 2.560 | `041627ecaf73720a…` |
| Ringan | 1060x480 | `patches-480p-shadow512-mobile-max+wide-1060x480+cheats+litehud.bin` | 3.167 | `35f13d872fe36feb…` |
| Super Ringan | 800x360 | `patches-360p-shadow512-mobile-max+wide-800x360+cheats+litehud.bin` | 3.167 | `cd5005ab5d0981f8…` |
| Tinggi | 1600x720 | `patches-720p+wide-1600x720+cheats+litehud.bin` | 2.407 | `ce328f57cfd64e4d…` |
| Ultra Ringan | 620x280 | `patches-270p-shadow512-mobile-max+wide-620x280+cheats+litehud.bin` | 3.167 | `9be2f34f932a6366…` |

Layer saja (719 B): 1060x480 `0e699ccc…`, 1200x540 `eaf346d9…`, 800x360 `2e57b355…`, 1600x720 `1014ec0f…`, 620x280
`c7ad1088…` (`build/widemenu/patches-wide-*.bin`). Log Ringan di HP: `Patches: 69 writes, 2039 bytes` (1.1.0: 68, 1703).

### 14.4 Temuan lain dari log yang sama (bukan layar lebar)

- **Glyph magenta** (`s2`) dan **bentuk hitam** di 3D (`s1`, 3× "GPU macet", fence 3,1 s, gpubusy 100 %): env.txt owner
  berisi `B4S_BC_TRANSCODE=all` (log: "forced on: sampled textures BC1 -> ETC2 ...", 139 tekstur EAC/ETC2). Adreno
  membaca BC langsung, jadi konversi paksa ini jalur yang tidak biasa di Adreno; sesi berikutnya tanpa Layar lebar
  (860x480) juga punya 2 stall. Bentuk hitam mengikuti siluet pohon/semak (masalah tekstur/alpha), bukan target render
  16:9 yang dibaca di 20:9 (itu akan memberi gambar bergeser atau pita di kanan). Penyebab yang paling mungkin:
  konversi paksa. Perlu cek terpisah tanpa `B4S_BC_TRANSCODE`.
- "Font canary" krixsan adalah perbaikan stack canary (crash dialog Jepang), tidak terkait glyph rusak.

### 14.5 Uji HP (belum jalan)

Perlu APK dengan modul baru (dan layer baru di Java). Dengan modul lama menu tetap di kiri.

1. Pengaturan › Grafis: Ringan, Layar lebar aktif (POCO X6: 1060x480). Log: baris `wide 1060x480 (Layar lebar)`,
   `recomp: N patched variants` menyebut `0xaec2d0`, tidak ada `0xaec2d0` di "functions differ".
2. **Judul:** logo dan teks "タッチパッド..." di tengah layar (pusat ≈ x 1356 dari 2712), latar nebula penuh.
3. **Menu utama:** kolom menu di posisi 16:9 yang di tengah (geser ≈ 263 px layar ke kanan dari sekarang).
4. **Pilih karakter:** grid potret dan seni karakter di tengah; tepi kanan seni di ≈ x 2440; latar di kedua sisi.
5. **Persiapan** (自由合戦 → karakter): menu kiri, panel kanan, bar bawah dalam satu kotak 16:9 di tengah.
6. **Pause** (Options di battle) dan **各種設定:** di tengah (pause sudah CenterCenter; settei sekarang ikut).
7. **Battle:** gauge kiri-bawah dan gauge jenderal di tepi kiri, minimap di tepi kanan, koban/kill seperti sebelumnya;
   kotak dialog battle seperti 1.1.0 (hud00 dikecualikan).
8. Dialog cut-in (idrama) dan banner `nagure` di tengah, bila muncul.
9. Pembanding: Layar lebar mati → semua sama dengan 1.1.0 (layer tidak dipakai).

**Belum diketahui:** layar 2 pemain (persegi setengah layar: LeftTop di tengah tiap setengah), GUI yang digambar ke
target di luar layar lebih lebar dari 16:9 (tidak ditemukan), `stage_sel*`/`titlmotif` (Alignment 0).
**Update 2026-12-11:** di layar 2 pemain gauge dan nama musuh tergambar di x/2 karena lebar desain proyeksi HUD
(`0x1063e4c`, `1080 × W / H`) hanya benar untuk layar penuh; perbaikan `--hud-proj-viewport` (layer 13 tulisan, varian
`g_1d8bc0_p91579c9b` di modul v8.2 `16c8326d` dan ARMv8.0 `29c84551`): [splitscreen-gauges-2026-12-11.md](splitscreen-gauges-2026-12-11.md).

### 14.6 File

- `tools/bbprobe/make_patches.py`: `gui_center_patch()`, `--gui-center` (butuh `--gui-uniform`), bagian dari
  `--wide-layer` (14 tulisan).
- `tools/bbprobe/gui_center_test.c`: uji native fungsi asli vs patch (butuh dump image sendiri, tidak di git).
- `tools/app/check_wide_layer.py`: `--layered --module` juga menuntut varian native `0xaec2d0`.
- `app/src/main/java/io/github/dezer04/b4s/AppFiles.java`: `widePatch` 14 tulisan.
- `app/src/main/assets/teks/yang-baru.txt`: baris 1.1.1.
