# Roadmap Optimasi Performa B4S-Android (2026-12-02)

> **Konvensi pelabelan bukti:**
> - **`[Terverifikasi: data B4S]`** — diukur langsung di perangkat/kode repositori B4S-Android.
> - **`[Terverifikasi: riset web]`** — dikonfirmasi dari dokumentasi resmi (Qualcomm, Khronos/Arm, Android/AOSP, Mesa/Igalia) atau kode/laporan proyek sumber terbuka yang ditautkan.
> - **`[Estimasi]`** — proyeksi rekayasa berbasis model waktu frame (*critical path*), batas Amdahl, dan karakter perangkat keras; wajib dikonfirmasi lewat uji A/B di HP.

---

## 1. Diagnosis Jalur Kritis (*Critical Path*) Saat Ini

Sebelum menyusun prioritas, penting melihat **di mana waktu frame benar-benar habis** pada skenario battle (*Free Battle Osaka*, 540p, bayangan 512²) berdasarkan data ukur `[Terverifikasi: data B4S]`:

| Komponen / Metrik | Poco X6 (SD 7s Gen 2, Adreno 710, Turnip Mesa 27-devel) | Snapdragon 8 Elite (Adreno 830, Qualcomm 512.800) |
|---|---|---|
| **FPS battle & budget frame saat ini** | ~16–17 fps (**~59–62 ms/frame**) | ~26 fps (**~38,5 ms/frame**); menu ~38 fps (26,3 ms) |
| **Main thread (`SDLThread`) menunggu GPU label** | **52–58%** (~31–36 ms menunggu; kerja aktif ~24–28 ms, termasuk `sRender` & overhead clock 1,5–1,9 GHz) | **52%** (~20 ms menunggu; kerja aktif ~18,5 ms) |
| **Biaya decode aktif `GpuComm`** | 16,7 µs × ~1.200 draw ≈ **~20 ms/frame** | 3,7–4,9 µs × ~1.200 draw ≈ **~4,4–5,9 ms/frame** |
| **`GpuComm` terblokir `WaitHostCopies` (`bb:VkRecorder`)** | **50–57%** → total serial `GpuComm`+recorder **~40–47 ms/frame** | **36–65%** → total serial `GpuComm`+recorder **~8–17+ ms/frame** |
| **Beban GPU murni (540p + 512² shadows)** | `[Estimasi]` **~20–27 ms/frame** (dari profil 2048²: 53,8 ms total − 16,8 ms idle GPU − ~9–11 ms penghematan 2048²→512²) | `[Estimasi]` **~5–10 ms/frame** (Adreno 830 punya arsitektur **3-slice + 12 MB GMEM** `[Terverifikasi: riset web]`) |
| **Bottleneck #1 saat ini** | **Serialisasi 1-frame-in-flight** + **stall `WaitHostCopies`** + **CPU per-draw `GpuComm`/`VkRecorder`** (~40–47 ms) | **Serialisasi 1-frame-in-flight** (main thread diam 52%) + **overhead recording driver Qualcomm 512.800** (~100 tiny pass, 12.678 CB binds, rebind penuh) |

### Mengapa Adreno 710 dan Adreno 830 Bereaksi Sangat Berbeda?
1. **Di Poco X6 (Adreno 710 + Turnip):** Masalahnya berjenjang dua lapis. Saat ini *bottleneck* utama adalah jalur CPU serial (`Main → Submit → GpuComm+VkRecorder WaitHostCopies → EOP Label`). Namun begitu *overlap* CPU/GPU terbuka, plafon kedua langsung menyusul di **GPU Adreno 710 (~20–27 ms)** + **pembatasan clock termal CPU A78 HyperOS (2,4 → 1,9 → 1,5 GHz)** (`[Terverifikasi: data B4S]` di [thermal-hyperos.md](thermal-hyperos.md)).
2. **Di Snapdragon 8 Elite (Adreno 830 + Qualcomm 512.800):** Di 540p + bayangan 512², GPU Adreno 830 hampir menganggur karena seluruh *render target* 960×540 RGBA8+D32S8 (~4,7 MB) muat di **12 MB GMEM on-chip** (`[Terverifikasi: riset web]`). Battle baru mencapai ~26 fps (kurang ~5 ms dari batas mode 30 fps bawaan battle game di `0x56060`, lihat [phase3-renderer.md](phase3-renderer.md#L196-L200)) **bukan karena GPU lambat**, melainkan karena **serialisasi label EOP**, **stall `WaitHostCopies`**, **biaya recording driver Qualcomm proprietary** (100+ *render pass* kecil, *push descriptor* / update descriptor & vertex input berulang tiap draw), dan **waktu kerja main thread** (~18,5 ms).

---

## 2. Sintesis Temuan Riset (Menjawab 5 Pertanyaan Riset)

### Q1. Emulator & Port PS4 di Android: Translasi GPU & Frame Pipelining
- **Realitas ekosistem PS4 di Android `[Terverifikasi: riset web]`:**
  - **Turunan shadPS4 di Android** — seperti [`shadps4-arm64`](https://github.com/zenithblue-oss/shadps4-arm64) (ekosistem Bachata S4), `onRps4`, serta port khusus judul tunggal seperti [`gow3_android`](https://github.com/zFitness/gow3_android) dan [`tlou-remastered-android`](https://github.com/erickmendes22/tlou-remastered-android) — **semuanya masih menerjemahkan PM4→Vulkan** turunan `shadPS4` di atas FEXCore atau Box64. Belum ada satu pun yang mengganti backend grafis di level *game engine*.
  - **Kinerja yang dilaporkan:** Pada fork shadPS4 Android umum, game 2D/indie (*Undertale*, *Sonic Mania*) mencapai 30–50 fps di flagship Snapdragon + Turnip, sedangkan judul 3D AAA masih eksperimental, berat di translasi CPU (FEX/Box64) + parsing PM4 + *shader stutter*, dan banyak bergantung pada pemangkasan ukuran ring buffer/VMA (mis. upload ring diturunkan ke ~64 MiB agar tidak OOM), patch resolusi, dan ADPF (`[Terverifikasi: riset web]`).
  - **Klarifikasi proyek yang ditanyakan `[Terverifikasi: riset web]`:**
    - **"Obsidian"**: **Tidak ada emulator PS4 nyata bernama Obsidian** (di Play Store/APK, nama itu merujuk pada aplikasi palsu/adware atau aplikasi catatan). Proyek PS4 nyata dengan nama mirip adalah **[Obliteration](https://github.com/obhq/obliteration)** — penulisan ulang kernel PS4 dalam Rust + hypervisor (KVM/WHP) khusus PC/macOS, **bukan** emulator Android.
    - **[Kenji-NX](https://github.com/Kenji-NX/Android-Releases)** (turunan Ryujinx C# untuk Android, `libryujinx_bionic`) adalah **emulator Nintendo Switch**, bukan PS4.
    - **[RPCSX / rpcsx-ui-android](https://github.com/RPCSX/rpcsx-ui-android)** adalah frontend Android berbasis `libadrenotools`+Turnip yang secara praktis baru menjalankan beban kerja PS3/homebrew, belum komersial 3D PS4 di ponsel.
  - **Apa yang terbukti berhasil di upstream `shadPS4` & fork performa (seperti Bloodborne/GR2 forks) `[Terverifikasi: riset web]`:**
    - Memisahkan `GpuComm` dan perekaman Vulkan secara paralel atau per-chunk, *sparse arena* dengan `VK_KHR_buffer_device_address` (PR `#15696`), pemangkasan pemindaian halaman *texture cache* (`FindImageFromRange`, PR `#16408`), *batched buffer uploads*, **`BB_HOST_COPY_WAITS` selektif** (hanya menunggu *host copy* yang rentangnya tumpang tindih dengan tulis guest), serta *render pass merging*.
  - **Posisi B4S-Android:** Dengan seluruh 51.345 fungsi sudah *statically recompiled* ke `librecomp.so` (fallback FEX tinggal 14–22×/dtk `[Terverifikasi: data B4S]`), **B4S-Android sudah jauh melampaui semua port PS4 Android lain di sisi CPU** — sehingga bottleneck B4S kini jauh lebih mirip **port native/DXVK** daripada emulator JIT tradisional.

### Q2. Proyek Static Recompilation + Native Renderer: Pelajaran untuk `nDraw native`
Perbandingan proyek *static recompilation* nyata `[Terverifikasi: riset web]`:

| Proyek | Titik Intersepsi GPU | Cara Menjaga *Correctness* | Pelajaran Langsung untuk `nDraw native` B4S |
|---|---|---|---|
| **[Unleashed Recompiled](https://github.com/hedge-dev/UnleashedRecomp)** ([`XenonRecomp`](https://github.com/hedge-dev/XenonRecomp) + `XenosRecomp` + **[`Plume`](https://github.com/renderbag/plume)**) | **Hook level API mesin (`D3DDevice`/`GuestDevice` di `video.cpp`)**, *bukan* PM4 ring buffer Xenos; shader dikompilasi AOT/load-time via `XenosRecomp` → HLSL → SPIR-V/DXIL | Mempertahankan mesin *Hedgehog Engine* utuh sebagai kode C++ hasil recomp; abstraksi RHI tipis (`Plume`) + *pipeline cache* | **Preseden paling mirip dengan `nDraw native`!** B4S bahkan lebih bersih karena hanya punya **1 choke point (`0xdbf170`)**, 7 tipe command, 0 compute, 0 indirect draw, 0 query (`[Terverifikasi: data B4S]` di [ndraw-native-feasibility.md](ndraw-native-feasibility.md)). |
| **[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk)** & **[ReGPU](https://github.com/zer0ducksgiven/ReGPU)** (port XenonRecomp lain: *NFS:MW*, *MGR*, *Silent Hill*) | **Ring buffer perintah GPU Xenos (PM4-equivalent)** langsung ke D3D12/Vulkan | Tidak terikat ke satu *engine*; seluruh *register state* & *EDRAM resolve* tetap akurat sesuai perangkat keras | Peringatan: mengganti jalur perintah di level *engine* hanya layak jika fokus pada **satu game/engine** (cocok untuk B4S!) dan seluruh *call site* sudah dipetakan 100%. |
| **[N64Recomp / Zelda64Recomp](https://github.com/Zelda64Recomp/Zelda64Recomp)** + **[RT64](https://github.com/rt64/rt64)** (juga [Android fork](https://github.com/linkzenic/Zelda64Recomp-Android)) | Intersepsi *Display List* (GBI) + injeksi *hook* transformasi untuk interpolasi HFR | **Tidak memakai hack spesifik game**; mengemulasi semantik *color combiner* RDP secara matematis + **ubershader** saat PSO belum siap agar 0 stutter | Pertahankan akurasi di level GCN (pakai ulang GCN→SPIR-V & `TextureCache` shadPS4); **jangan** menulis ulang tiling/format/shader MT Framework dengan tebakan manual. |
| **`sm64ex` (`Fast3D`)** vs **Ship of Harkinian + RT64** | Menerjemahkan makro *Display List* langsung ke shader OpenGL/D3D generik | Lebih ringan, tetapi abstraksi terlalu tinggi menimbulkan artefak presisi Z, *clamping*, dan *blending* | Jangan mengabstraksi terlalu jauh dari register GCN yang tersimpan di objek `nDraw` (`BlendState`, `DepthStencilState`, `RasterizerState`, `T#`, `S#`). |
| **[ps3recomp](https://github.com/ps3recomp/ps3recomp)** (*Drakengard 3*, *Resistance 2/3*) | HLE `cellGcmSys` menangkap FIFO RSX → backend Vulkan/D3D12 (sering meminjam inti RSX RPCS3) | Menggabungkan HLE tipis di *command stream* dengan backend grafis matang | Validasi bertahap: pakai *shadow decoder* + *frame dump* untuk membandingkan output `nDraw` vs PM4 frame-per-frame sebelum mematikan PM4. |

**3 Pelajaran Kritis Spesifik untuk `nDraw native` di atas GCN (PS4):**
1. **Kunci cache pada objek persisten, BUKAN objek per-frame!** Di [ndraw-native-feasibility.md §11.4](ndraw-native-feasibility.md#L557-L565) `[Terverifikasi: data B4S]`, `RT set`, `state set`, dan `binding` dibuat ulang tiap frame di blok `frame % 3`, sedangkan **`RTV`/`DSV`, `Texture`, `Sampler`, `BlendState`, `DepthStencilState`, `RasterizerState`, `Pass`/`Shader`, `InputLayout`, `VB`/`IB`** bersifat persisten! Kunci *object-identity cache* harus memakai pointer objek persisten di dalamnya (dengan invalidasi di destruktor / *deferred release* `0xd17950`, `0xd10110` atau cek `epoch`).
2. **Pre-kompilasi / AOT Shader (`BasaraShaderPackage` `.spk`) seperti `XenosRecomp`:** Karena 100% shader B4S tetap antar frame (`[Terverifikasi: data B4S]`), mengekstrak/mengompilasi SPIR-V secara *ahead-of-time* (saat instalasi atau muat pertama) + `VkPipelineCache` menghilangkan *pipeline creation stutter* dan *hashing* key 300-byte per draw.
3. **Nilai terbesar `nDraw native` bukan menghapus parser PM4** (parsing PM4 hanya ~2,5% waktu `GpuComm` `[Terverifikasi: data B4S]`), melainkan: (a) **eliminasi rebind total** yang dipaksakan helper `0xdc1060`/`0xdc0dd0` pada 57% draw yang tekstur+samplernya sama, (b) **cache pipeline & descriptor set by-pointer** (154 pipeline key unik, 99% berulang), (c) **CB ring buffer dengan dynamic UBO offset** untuk 12.678 CB binds/frame, dan (d) **perencanaan render pass & barrier di level pass** sebelum merekam Vulkan.

### Q3. Praktik Terbaik Vulkan Adreno (6xx / 7xx / 8xx) & Turnip vs Qualcomm Proprietary
Dari [Qualcomm Adreno GPU Best Practices](https://docs.qualcomm.com/bundle/publicresource/topics/80-p2484-5/Adreno_GPU_Best_Practices.html), [KhronosGroup/Vulkan-Samples](https://github.com/KhronosGroup/Vulkan-Samples/tree/main/samples/performance), serta artikel teknis Igalia/Mesa ([Piliaiev 2022a](https://blogs.igalia.com/dpiliaiev/2022/07/13/lrz-adreno/), [2022b](https://blogs.igalia.com/dpiliaiev/2022/09/21/turnip-now-exposes-vulkan-13/), [2026](https://blogs.igalia.com/dpiliaiev/2026/09/21/turnip-evolution/), [Iglesias 2021](https://blogs.igalia.com/siglesias/2021/04/19/low-resolution-z-buffer-support-on-turnip/)) `[Terverifikasi: riset web]`:

1. **Render Pass Merging, `loadOp`/`storeOp`, dan Jebakan `SUSPENDING_BIT`:**
   - Memecah render pass memaksa tiler mem-flush GMEM → SysMem (*resolve*) lalu memuat kembali SysMem → GMEM (*unresolve*) pada pass berikutnya. Pada 2048² R32F+D32S8, 1× load+store = 75,4 MB (~4–6 ms pada LPDDR4X ~17 GB/s di Poco X6 `[Terverifikasi: data B4S]` di [adreno-tbr-audit.md](adreno-tbr-audit.md#L71-L78)).
   - Gunakan `VK_ATTACHMENT_LOAD_OP_CLEAR` (lipat `vkCmdClearColorImage` / `EliminateFastClear` ke `BeginRendering`), `VK_ATTACHMENT_STORE_OP_NONE` (core Vulkan 1.3) untuk depth/stencil *read-only*, dan `DONT_CARE` untuk depth bayangan yang tidak pernah disampel.
   - **Temuan krusial tentang `VK_RENDERING_SUSPENDING_BIT`/`RESUMING_BIT` di Turnip `[Terverifikasi: riset web]`:** Meskipun Turnip dapat menjahit pass suspend/resume dalam satu `vkQueueSubmit`, di `tu_cmd_buffer.cc` **Turnip kerap harus menonaktifkan/membatalkan pelacakan LRZ lintas batas suspend/resume** untuk menghindari korupsi. Oleh karena itu, **jangan memotong render pass di `Scheduler::MaybeSplit`** jauh lebih baik daripada memotong lalu menjahit dengan `SUSPENDING_BIT`!
2. **GMEM vs Sysmem & LRZ (Adreno 710 vs Adreno 830):**
   - **Adreno 710** punya GMEM kecil (perlu verifikasi via `KGSL_PROP_DEVICE_INFO`, estimasi ~512 KiB–1 MiB) dan bandwidth LPDDR4X sempit → `tu_autotune` (GMEM vs Sysmem), pemangkasan *reopen*, dan `STORE_OP_NONE`/`DONT_CARE` berdampak **besar**. LRZ rusak bila terjadi *depth clear* di luar pass, `discard`, atau perubahan arah `depthCompareOp`/write-enable di tengah pass; uji A/B `TU_DEBUG=sysmem|gmem|nolrz` + `TU_AUTOTUNE_ALGO=prefer_sysmem|profiled` wajib dilakukan di X6.
   - **Adreno 830 (Snapdragon 8 Elite)** menggunakan **arsitektur 3-slice dengan total 12 MB GMEM** (4 MB/slice) `[Terverifikasi: riset web]`. Pada 540p, hampir seluruh *pass* warna+depth muat sekaligus dalam sangat sedikit *tile* → penghematan bandwidth GMEM di 540p kecil efeknya, tetapi **penggabungan ~100 tiny render passes menjadi 1 pass** dan **pengurangan barrier** akan sangat memotong **overhead CPU driver Qualcomm 512.800**!
3. **Manajemen Descriptor (`Push Descriptors` vs `Dynamic UBO` vs `Descriptor Buffer`):**
   - **Qualcomm resmi merekomendasikan Dynamic UBO (`VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC`) dibanding push constants besar** (karena batas push constant Adreno ketat, biasanya 128 B) `[Terverifikasi: riset web]`.
   - **`VK_KHR_push_descriptor` adalah pedang bermata dua `[Terverifikasi: riset web]`:** Di Turnip efisien, **tetapi di driver proprietary Qualcomm (`vulkan.adreno.so`)** pemanggilan `vkCmdPushDescriptorSet` berfrekuensi sangat tinggi (~1.200 draw × ribuan binding) dilaporkan memicu overhead CPU & *shadow buffer/validation stalls* di emulator seperti Yuzu & Vita3K!
   - **`VK_EXT_descriptor_buffer` belum layak jadi prioritas sekarang `[Terverifikasi: riset web]`:** Pengalaman [`doitsujin/dxvk` #3069](https://github.com/doitsujin/dxvk/issues/3069) membuktikan `vkGetDescriptorEXT` mahal saat alamat buffer berubah tiap draw, dan driver proprietary Qualcomm punya adopsi/jalur optimasi yang tidak merata. **Kemenangan jauh lebih besar datang dari memisahkan descriptor set berfrekuensi rendah (tekstur+sampler persisten, 57% tidak berubah antar draw!) dari set berfrekuensi tinggi (Dynamic UBO ring buffer untuk CB) + `vkUpdateDescriptorSetWithTemplate` / pooled descriptor set**, persis arsitektur [DXVK](https://github.com/doitsujin/dxvk).
4. **Pipeline Caching & `VK_EXT_graphics_pipeline_library` (GPL):**
   - Wajib serialisasi `VkPipelineCache` ke disk. Di Turnip, `VK_EXT_graphics_pipeline_library` matang dan menghapus stutter kompilasi; di Qualcomm proprietary, `VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT` direkomendasikan Qualcomm untuk build rilis bila didukung (`[Terverifikasi: riset web]`).
5. **Turnip vs Driver Proprietary Qualcomm (Pelajaran Yuzu, Eden, Citron, Winlator, Dolphin, Vita3K) `[Terverifikasi: riset web]`:**
   - **Qualcomm proprietary (`libvulkan_adreno.so`):** Unggul di efisiensi daya/UBWC/integrasi *display stack* untuk game native standar, **tetapi** di emulator terkenal memiliki *CPU command-recording overhead* lebih tinggi (`vkCmdBeginRendering` kecil berulang, `vkCmdPushDescriptorSet`, `vkEndCommandBuffer`/`vkQueueSubmit` lock contention), *driver quirks* pada `VK_EXT_extended_dynamic_state` / `VK_EXT_vertex_input_dynamic_state` (pemicu *vertex explosion* / *stutter* di Yuzu/Eden/Citron), dan kebocoran memori / `VK_ERROR_DEVICE_LOST` pada DXVK/Winlator.
   - **Mesa Turnip (termasuk Adreno 830 / `a8xx`):** Dukungan awal Adreno Gen 8 (`a8xx` / Adreno 830) **sudah masuk upstream Mesa 26.0+** dan tersedia sebagai paket AdrenoTools komunitas `[Terverifikasi: riset web]`. Namun Turnip `a8xx` awal masih memiliki catatan *GMEM write page fault* di sebagian beban kerja (terkadang perlu `TU_DEBUG=sysmem`). Jadi di Snapdragon 8 Elite, **uji A/B Turnip `a8xx` (26.x/27-devel) vs Qualcomm 512.800** adalah eksperimen wajib yang sangat murah!

### Q4. Frame Pacing, Timing Game, ADPF, Thermal & Big-Core Placement di Android
- **Variable Timestep vs Fixed 30 FPS pada MT Framework `[Terverifikasi: data B4S]`:**
  - Di [phase3-renderer.md](phase3-renderer.md#L156-L200), `sMain` (`0xdabe40`) memakai *variable timestep* yang di-clamp oleh `mDeltaTimeLimite` (bawaan 2,0; sudah dinaikkan via `B4S_DELTA_LIMIT=4` agar tidak slow-motion sampai 15 fps). Battle secara bawaan berjalan pada **mode 30 fps (`29,97 fps`)** (`0x56060`), sedangkan sebagian menu di 60 fps.
  - **Rekomendasi dua profil perangkat:**
    - **Poco X6 (Adreno 710):** **Kunci 30 FPS (`B4S_FPS30=1`) di semua layar (termasuk menu!)** + pacing layar 60 Hz (`ANativeWindow_setFrameRate(30.0)` + `VK_GOOGLE_display_timing` / [`SwappyVk`](https://developer.android.com/games/sdk/frame-pacing)). Mengapa? Karena studi [Netmarble](https://developer.android.com/stories/games/netmarble-got-adpf) & [Lineage W](https://developer.android.com/stories/games/lineagew-adpf) (`[Terverifikasi: riset web]`) membuktikan **budget termal CPU+GPU adalah satu kolam bersama** — membiarkan menu lari uncapped/60 fps menghabiskan headroom termal sebelum battle dimulai! Tambahkan preset *"Long Session 25 FPS"* saat suhu baterai >38–40°C.
    - **Snapdragon 8 Elite (Adreno 830):** Sediakan pilihan eksplisit **(a) 30 FPS Kualitas Tinggi** (720p/1080p, bayangan 1024², pacing 33,3 ms mulus di panel 60/120 Hz via `SwappyVk`) dan **(b) 60 FPS Performa** (patch `0x56060` ke 60 fps di battle, karena port PC `basara4-native-pc` membuktikan MT Framework B4S berjalan baik di 60+ fps `[Terverifikasi: riset web]`, dengan catatan uji fisika/timing musou).
- **ADPF (`APerformanceHintManager` & `AThermal_getThermalHeadroom`) & Big-Core Placement:**
  - **Poco X6 (HyperOS / SD 7s Gen 2):** `[Terverifikasi: data B4S]` ADPF & `getThermalHeadroom` **ditolak/NaN** oleh vendor (7s Gen 2 tidak mendukung QAPE 4.0; lihat [thermal-hyperos.md](thermal-hyperos.md#L84-L92)). Solusi efektif di sini adalah: (1) pastikan perbaikan **re-check `sched_setaffinity` per detik dalam cpuset `top-app`** ([big-core-placement.md](big-core-placement.md)) aktif & terverifikasi (sebelumnya gagal `EINVAL` saat start sehingga 4 thread kritis terjebak di A55!), (2) **`B4S_LABEL_SLEEP=1`** agar thread utama tidak memanaskan 1 core A78 dengan spin-loop, dan (3) **gubernur termal prediktif** memakai `EXTRA_TEMPERATURE` baterai + `BATTERY_PROPERTY_CURRENT_NOW` (tanpa root) + `GameManager.setGameState(GAME_LOADING)` saat loading.
  - **Snapdragon 8 Elite (Adreno 830):** Mendukung **ADPF / Qualcomm QAPE penuh** (`[Terverifikasi: riset web]`, [Qualcomm QAPE docs](https://docs.qualcomm.com/doc/80-PK177-134/topic/google_adpf_and_qape.html)). Membuat `APerformanceHintSession` untuk `{SDLThread, GpuComm, bb:VkRecorder, rendering}` + polling `AThermal_getThermalHeadroom()` tiap ≥10 detik (dan integrasi [`SwappyVk`](https://developer.android.com/games/sdk/frame-pacing)) menjaga clock Oryon tetap presisi di layar 120 Hz tanpa *thermal cliff*.

### Q5. Multi-Frame in Flight yang Aman pada Konsol Berbasis GPU Label/Fence
Bagaimana Yuzu, Dolphin, RPCS3, dan shadPS4 melonggarkan *"1 frame in flight"* dan apa risikonya `[Terverifikasi: riset web]`?
1. **Model yang dipakai emulator matang:**
   - **Host-blocking sleep (bukan spin):** Dolphin (*idle skipping*), RPCS3, Yuzu (Host1x syncpoint), dan B4S (`B4S_LABEL_SLEEP`) mengganti *busy-wait* guest menjadi tidur kernel (`futex`), membebaskan daya/termal.
   - **Snapshot memori saat decode + *Bounded Lag* (Bukan label palsu tak terbatas):** Alih-alih menunggu Vulkan selesai merekam/mengeksekusi di GPU, emulator menyalin memori guest volatil (inline constants, dynamic VB/IB) ke *staging/stream ring* milik host **sebelum** menulis EOP label, lalu memasang **rem balik (*back-pressure*) keras** (`lag <= 1` atau `max_frames_in_flight = 2`) pada `vkQueueSubmit`/swapchain fence.
   - **Asynchronous Presentation dengan *Hard Queue Cap*:** Di [Yuzu Progress Report Desember 2023](https://yuzu-mirror.github.io/entry/yuzu-progress-report-dec-2023) (`[Terverifikasi: riset web]`), presentasi asinkron wajib di Android, **tetapi tanpa pembatasan keras antrean swapchain** (melebihi batas 6 frame saat FPS turun) menyebabkan **driver crash & input lag berat**; memaksa *wait* sebelum batas antrean memperbaiki stabilitas, *frametime*, dan *input lag* secara bersamaan. Di B4S-Android sendiri, `BB_FRAMES_AHEAD=2` terbukti lebih cepat daripada `3` (18,9 vs 17,8 fps `[Terverifikasi: data B4S]`).
2. **4 Mode Kegagalan jika Label Ditulis Terlalu Dini (*Dishonest Fences*) `[Terverifikasi: riset web]`:**
   - **Race / Use-After-Free memori dinamis (geometri/konstanta robek):** Jika `VkRecorder` masih membaca memori guest setelah EOP label ditulis, frame `N+1`/`N+2` menimpa *constant buffer*, DCB, atau dynamic VB/IB sebelum disalin. **Peringatan khusus untuk Ide #1 B4S:** Walaupun `sRender` punya 3 blok heap (`frame % 3`) dan 3 dynamic VB/IB, **daftar perintah `sRender` (`+0x8678c0`) hanya 2-buffered**, dan **`nDraw::CBufferSystem` serta DCB GfxContext belum terbukti 3-buffered** (`[Terverifikasi: data B4S]` di [ndraw-native-feasibility.md §11.4](ndraw-native-feasibility.md#L546-L565))! Maka **snapshot di decode thread (`BB_DECODE_COPIES=1`) jauh lebih aman daripada melepas label tanpa snapshot**!
   - **Stale GPU→CPU Readback:** B4S sangat beruntung di sini — hasil audit membuktikan **0 GPU queries, 0 compute dispatches, dan tidak ada occlusion query** (`[Terverifikasi: data B4S]`), sehingga risiko readback jauh lebih kecil dibanding game PS4/PS3 lain. Tetap pantau upload/overwrite tekstur dinamis (`uMovie` NV12 & UI).
   - **Queue Runaway & Input Latency:** Tanpa cap `BB_DECODE_COPIES_LAG=1` dan `BB_FRAMES_AHEAD=2`, input lag membengkak +2–4 frame dan *stream ring* membengkak/OOM.
   - **Hazard Render Target / Flip:** `RenderTarget` frame N di-clear sebelum selesai di-present; dihindari dengan tetap menjaga sinkronisasi *swapchain semaphore/fence* di sisi Vulkan host.

---

## 3. Evaluasi 4 Ide yang Sudah Dimiliki + Ide Tambahan

| Ide | Penilaian Berbasis Bukti | Keputusan & Penyempurnaan |
|---|---|---|
| **1. Early end-of-frame label (`frame % 3`)** | **SANGAT TEPAT sebagai prioritas #1**, namun melepas label *tanpa* snapshot berisiko race pada `CBufferSystem` & DCB yang belum diverifikasi 3-buffered. | **Gunakan `BB_DECODE_COPIES=1` + `BB_DECODE_COPIES_LAG=1`** (sudah ada di [pm4-cpu-path.md](pm4-cpu-path.md#L251-L309)) terlebih dahulu — 100% aman secara memori, menghilangkan stall 36–65% hari ini juga! Baru pertimbangkan zero-copy `frame % 3` jika profil menunjukkan memcpy di decode thread benar-benar menjadi bottleneck dan `CBufferSystem`/DCB terbukti ≥3-buffered. |
| **2. Native draw front end (`nDraw native`)** | **BENAR secara arsitektur jangka panjang**, karena 1 choke point (`0xdbf170`), 154 pipeline key (99% berulang), 57% tekstur+sampler sama antar draw, dan ~60% biaya `GpuComm` ada di re-binding. | **Jangan lompat langsung ke rewrite 4–6 bulan!** Terapkan **Fase 2 (Hybrid/Incremental)** dulu: bind-skipping + Dynamic UBO ring + persistent descriptor set cache + pass merging. Baru masuk ke `nDraw native` penuh di Fase 3 jika Fase 2 belum mampu membawa `GpuComm`+`VkRecorder` di bawah budget target (33 ms di X6 / 16,7 ms di 8 Elite). |
| **3. Optimasi GPU Tiler Mobile (merge ~100 pass, loadOp/storeOp, barrier, shadow/preset)** | **TERBUKTI TINGGI** untuk Adreno 710 (GPU) **dan** Adreno 830 (CPU driver overhead dari 100 pass kecil!). | Prioritaskan **eliminasi ~100 tiny passes (`vs 3cd93830`) + cegah `MaybeSplit` memotong pass besar + `STORE_OP_NONE` + folding `ClearImage`→`LOAD_OP_CLEAR` + preset game (`--no-water-reflection`, `--motion-blur simple`, `B4S_PRESENT=fast`)**. Hindari `SUSPENDING_BIT` karena mematikan LRZ di Turnip. |
| **4. Kode rekompilasi lebih kecil & cepat (hot/cold, `-Os`, no flag mat., 111→97 MB)** | **Bernilai strategis & termal**, tetapi **bukan pembatas FPS saat ini** (main thread sedang menunggu GPU 52–58%). | Jalankan paralel berprioritas menengah untuk **efisiensi termal/I-cache** sekarang, lalu perkuat di Fase 2/3 dengan **ARMv8.2 `LDAPR` (`FEAT_LRCPC`) + elisi TSO untuk akses stack lokal** saat main thread (~18–25 ms) naik menjadi bottleneck menuju 30 fps stabil (X6) / 60 fps (8 Elite). |
| **+ Baru A: Audit Driver Adreno 830 (Turnip `a8xx` vs Qualcomm 512.800) & Jalur Non-Push-Descriptor untuk Qualcomm** | Qualcomm 512.800 punya CPU overhead tinggi pada `vkCmdPushDescriptorSet` & banyak `BeginRendering`; Turnip `a8xx` sudah ada di Mesa 26+. | **Quick win diagnostik & optimasi besar khusus Snapdragon 8 Elite!** |
| **+ Baru B: Perbaikan Big-Core Placement + `B4S_LABEL_SLEEP` + ADPF selektif (8 Elite) / Thermal Governor baterai (X6)** | Di Poco X6, bug `EINVAL` cpuset membuat 4 thread kritis sempat jatuh ke A55; di 8 Elite, ADPF/QAPE & Swappy siap dipakai penuh. | **Wajib diverifikasi sebelum benchmark apa pun**, agar data A/B tidak terkontaminasi oleh core placement & throttling! |
| **+ Baru C: Perbaikan `bb:VkRecorder` (`B4S_FAST_COPY=1`, `B4S_RCPC`, hapus `notify_all`/copy, skip `vkCmdSetVertexInputEXT` redundan)** | `bb:VkRecorder` adalah penyebab utama GpuComm terblokir 36–65%; 21–40% recorder habis di `CopySparseSerial` (`ldarb` stall) + `memcpy` + panggilan driver redundan. | **Quick win + kerja menengah berimbas ganda** di 710 maupun 830. |

---

## 4. Roadmap Performa Berfase

### Fase 1: Quick Wins (Hitungan Hari: 1–7 Hari)
*Fokus: menghilangkan serialisasi pipeline, stall recorder, bug placement/thermal, pass split yang mudah, dan preset game/driver — mayoritas kodenya bahkan sudah ada atau butuh perubahan kecil.*

| # | Item Optimasi | Estimasi Gain Adreno 710 (Poco X6) `[Estimasi]` | Estimasi Gain Adreno 830 (SD 8 Elite) `[Estimasi]` | Risiko | Upaya (*Effort*) | Cara Mengukur |
|---|---|---|---|---|---|---|
| **1.1** | **Verifikasi fondasi: Big-core placement (`B4S_PLACE_RECHECK=1`) + `B4S_LABEL_SLEEP=1` + `B4S_PRESENT=fast` + `B4S_FPS30=1` (khusus X6)** | Menstabilkan clock A78 lebih lama; hilangkan ~4,3 ms presenter + spin 1 core; mencegah drop dari ~22–28 ke ~15 fps karena jatuh ke A55 / panas awal | Pada 8 Elite: hilangkan ~1–2 ms presenter & cegah main-thread spin boros daya | **Rendah** (sudah diimplementasikan di repo) | **0,5–1 hari** (uji A/B & verifikasi log) | Cek `grep "[threads ]" game.log` (4 thread di A78/Prime), `GPU label waits: late ≈ 0`, `B4S_GPU_STATS` fps & `big cores: limit MHz` selama battle 5 menit. |
| **1.2** | **Aktifkan overlap CPU/GpuComm/Recorder: A/B `BB_DECODE_COPIES=1` (`LAG=1` & `LAG=2`) + `BB_PM4_*=1` + `B4S_FAST_COPY=1` + `B4S_RCPC`** *(Alternatif pembanding: `PoolSmallCopies=0` / toggle 524288)* | **+4 sampai +7 fps** (~16–17 → **~20–24 fps**, **+25–42%**) — memangkas `blocked: host copies` 50–57% → ~0% & membuka overlap main thread (~20 ms) dengan GpuComm+Recorder+GPU | **+4 fps (mentok 30 fps penuh di battle!)**; di menu/60fps: **+10 sampai +18 fps** (~38 → **~48–56 fps**) — memutus 52% idle tunggu label & 36–65% stall recorder | **Rendah–Sedang** (ubah urutan EOP sebelum record; +≤1 frame input latency; audit closure sudah dilakukan di [pm4-cpu-path.md](pm4-cpu-path.md)) | **1–2 hari** (A/B + uji soak visual 15 menit) | `BB_FRAME_STATS=1`: `blocked: host copies` (~0%), `blocked: recorder`, `GPU thread us/draw` (naik ~10% wajar), `GPU label waits %` turun drastis, dan cek visual tidak ada kedipan/geometri robek. |
| **1.3** | **Cegah `Scheduler::MaybeSplit` memotong render pass besar (`BB_VK_SEGMENT_KB=1024` / tunda split jika render area ≥ 1 Mpx) + `STORE_OP_NONE` untuk depth/stencil read-only** | **−0,5 sampai −2,5 ms GPU** (+0,5–1,5 fps di 512² shadows; **−2 sampai −6 ms** di 1024²/2048² shadows dalam mode GMEM) + kurangi *reopen* | **−0,5 sampai −1,5 ms CPU recorder** (lebih sedikit `EndRendering`/`BeginRendering` + *layout re-validation* di Qualcomm 512.800) | **Rendah** (`STORE_OP_NONE` adalah Vulkan 1.3 core) | **1–2 hari** | `BB_GPU_PROFILE=1` + counter R4 (`BeginRendering(resume=true)` → ~0) + `BB_FRAME_STATS=1`. |
| **1.4** | **Audit & A/B profil tiler + driver di kedua perangkat:**<br>• **X6 (710):** A/B `TU_DEBUG=sysmem\|gmem\|nolrz`, `TU_AUTOTUNE_ALGO`, verifikasi ukuran GMEM via `KGSL_PROP_DEVICE_INFO`, dan `BB_PASS_BREAK_TRACE=1` untuk ~100 tiny passes (`vs 3cd93830`)<br>• **8 Elite (830):** A/B **Turnip `a8xx` (Mesa 26.x/27-devel)** vs **Qualcomm 512.800**, plus rekam `BB_GPU_PROFILE=1` & `simpleperf` | **+1 sampai +3 fps** bila mode tiler/LRZ default tidak optimal; sekaligus memberi data pasti akar penyebab ~100 tiny passes | **Potensi +3 sampai +12 fps (di mode 60fps/menu)** jika Turnip `a8xx` memangkas overhead recording Qualcomm 512.800 — atau menjadi data penentu untuk optimasi khusus driver Qualcomm di Fase 2 | **Rendah** (eksperimen env/driver saja; waspada *GMEM fault* di Turnip `a8xx`, siapkan pembanding `TU_DEBUG=sysmem`) | **1–2 hari** | Matrix A/B cool-start (`app_bench.sh` / `COOL=40`), bandingkan total GPU ms, `GPU idle`, `blocked: host copies`, `GPU thread us/draw`, dan stabilitas visual. |
| **1.5** | **Aktifkan preset game Mobile di battle (`--no-water-reflection`, `--motion-blur simple`, opsional `--skip-filters dof,bokeh,bloom,godrays`, serta selesaikan `-biasfix` shadow 512²/1024²)** | **−4,5 sampai −7,5 ms GPU + pengurangan draw CPU** → **+2 sampai +4 fps** (mendorong X6 mendekati **24–28 fps** bila digabung dengan 1.2–1.4) | Tidak perlu dimatikan di 540p (GPU 830 masih longgar); berguna sebagai opsi **preset baterai/60fps** di 720p/1080p | **Rendah** (patch sudah tersedia di [mobile-preset.md](mobile-preset.md); perubahan visual ringan di refleksi air & motion blur) | **1–2 hari** (A/B + QA visual air/efek & bias bayangan) | `BB_GPU_PROFILE=1` (pastikan pass 480×270 `1249a401` dan 48×27 `c9cbf225` hilang) + `B4S_GPU_STATS=1` (draw count & fps) + tangkapan layar. |

**Target hasil akhir Fase 1 `[Estimasi]`:**
- **Poco X6 (Adreno 710, 540p, 512²):** ~16–17 fps → **~23–27 fps** (dan jauh lebih stabil secara termal).
- **Snapdragon 8 Elite (Adreno 830, 540p, 512²):** ~26 fps → **30 fps terkunci penuh di battle**, dan menu/mode 60fps naik dari ~38 → **~50–60 fps**.

---

### Fase 2: Pekerjaan Menengah (Hitungan Minggu: 2–6 Minggu)
*Fokus: menghapus penyebab utama overhead per-draw CPU, overhead driver Qualcomm, dan 100 tiny render passes **di dalam jalur renderer yang ada** (memetik 70–80% manfaat `nDraw native` dengan risiko jauh lebih rendah), ditambah frame pacing & optimasi TSO kode rekompilasi.*

| # | Item Optimasi | Estimasi Gain Adreno 710 (Poco X6) `[Estimasi]` | Estimasi Gain Adreno 830 (SD 8 Elite) `[Estimasi]` | Risiko | Upaya (*Effort*) | Cara Mengukur |
|---|---|---|---|---|---|---|
| **2.1** | **Hilangkan ~100 tiny render passes (`vs 3cd93830`) + lipat `ClearImage` → `LOAD_OP_CLEAR` + `DONT_CARE` depth bayangan**<br>Berdasarkan hasil `BB_PASS_BREAK_TRACE=1` (Item 1.4): pindahkan *barrier* / *staging upload* keluar dari tengah render pass (batch di awal pass atau sebelum `BeginRendering`), skip barrier redundan, lipat `EliminateFastClear` / compute clear ke `LOAD_OP_CLEAR`. | **−1,5 sampai −4 ms GPU** & **−1 sampai −2 ms CPU recorder** → **+1,5 sampai +3 fps** (dan hemat signifikan jika naik ke bayangan 1024²) | **−2 sampai −5 ms CPU recorder di Qualcomm 512.800** (mengurangi ~99 pasang `vkCmdBeginRendering`/`EndRendering` & barrier tracking di `vulkan.adreno.so`) → **+5 sampai +12 fps di mode 60fps** | **Sedang** (harus teliti pada hazard read-after-write jika barrier digeser ke depan pass) | **1–2 minggu** | `BB_GPU_PROFILE=1` (pass `vs 3cd93830` turun dari ~100 begins/frame → 1–3), `BB_PASS_OPS_TRACE=1` (R3), dan uji regresi visual (termasuk efek partikel/HUD/bayangan). |
| **2.2** | **Redundant State & Descriptor Elimination + Dynamic UBO Ring untuk Constant Buffers (Pendekatan DXVK di jalur sekarang)**<br>• Pisahkan set tekstur+sampler (cached by-hash/object, **skip bind jika sama dengan draw sebelumnya — 57% dari semua draw!**) dari set CB.<br>• Ganti ribuan copy+descriptor churn (12.678 CB binds / 2,5 MB per frame) menjadi **Dynamic UBO ring buffer** (`VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC`) atau *pooled descriptor set* + `vkUpdateDescriptorSetWithTemplate` (sangat penting untuk **driver Qualcomm proprietary** agar tidak menghajar `vkCmdPushDescriptorSet`!).<br>• Skip `vkCmdBindPipeline` dan `vkCmdSetVertexInputEXT` ketika identik dengan draw sebelumnya dalam satu *epoch*.<br>• Cache cepat `TryPreparedPipeline` (kurangi 8% CPU `GpuComm` dari SRT walk & 300B XXH3). | **Pemangkasan `GpuComm` + `VkRecorder` sebesar ~30–45%** (16,7 µs → **~9–11 µs/draw**; −8 sampai −10 ms CPU/frame) → **+3 sampai +5 fps** (mendorong X6 menuju **27–30 fps terkunci!**) dan menurunkan konsumsi watt/panas drastis | **Pemangkasan CPU `GpuComm`+`VkRecorder` sebesar ~40–55%** (sangat besar di Qualcomm 512.800 karena memangkas ribuan `vkCmdPushDescriptorSet` & `vkCmdSetVertexInputEXT`) → membuka jalan **60 fps penuh di battle 540p/720p** | **Sedang** (butuh verifikasi ketepatan invalidasi *epoch* & *descriptor layout* pada shader yang memakai banyak CB; sediakan toggle A/B) | **2–4 minggu** | `BB_FRAME_STATS=1` (`us/draw`, `blocked: recorder`), `simpleperf` pada `GpuComm` dan `bb:VkRecorder` (persentase `BindResources`/`UpdateDescriptors`/driver `libvulkan`), serta jumlah panggilan `vkCmdBindDescriptorSets`/`vkCmdPushDescriptorSet` via counter. |
| **2.3** | **Optimasi `librecomp.so`: Hot/Cold Splitting + `-Os` Cold + Elisi Flag + `FEAT_LRCPC` (`LDAPR`) & Elisi TSO untuk Akses Stack Lokal**<br>• Lanjutkan pemangkasan 111 MB → ~55–75 MB (profil battle untuk memisahkan ~3.000 fungsi panas di segmen tersendiri agar L1i/iTLB optimal).<br>• Gunakan instruksi `LDAPR` (`-march=armv8.2-a+rcpc` pada A78, dan `rcpc3` pada Oryon 8 Elite) menggantikan `LDAR` penuh untuk load TSO, serta lepaskan ordering acquire/release pada akses stack (`[rsp+...]`) yang terbukti non-escaped.<br>• Naikkan 4 fungsi label-wait ke native penuh agar fallback FEX → ~0. | **−15 sampai −25% waktu CPU main thread** (~20–25 ms → **~15–19 ms**) & **hemat daya/panas signifikan** → menjaga clock A78 lebih lama di ≥1,9 GHz (sangat krusial setelah Fase 1 & 2.2 membuka beban main thread!) | **−20 sampai −35% waktu CPU main thread** (~18,5 ms → **~11–14 ms**) → **prasyarat mutlak untuk 60 fps (budget 16,7 ms!) di battle Snapdragon 8 Elite** | **Sedang** (harus lolos *differential test* 33.800+ fungsi + uji soak multi-thread untuk memastikan elisi TSO stack aman 100%) | **2–3 minggu** (bertahap di `lifter` + `difftest`) | `tools/recomp/difftest` (0 regresi), `SDLThread` CPU ms/frame (di luar `b4s_label_wait`), `simpleperf` cache-miss (`L1-icache-load-misses`), ukuran `librecomp.so`, dan suhu/watt (`CURRENT_NOW × V`). |
| **2.4** | **Frame Pacing Profesional (`SwappyVk` / `VK_GOOGLE_display_timing`), ADPF (8 Elite), Gubernur Termal Prediktif (X6), & Mode 60 FPS Battle (8 Elite)**<br>• Integrasikan `SwappyVk` (atau sempurnakan `VK_GOOGLE_display_timing`) untuk *frame pacing* 33,3 ms (30 fps) & 16,7 ms (60 fps) tanpa judder di layar 60/120 Hz.<br>• Aktifkan `APerformanceHintSession` + `AThermal_getThermalHeadroom()` pada perangkat yang mendukung (SD 8 Elite / QAPE).<br>• Pada HyperOS/X6 (ADPF ditolak): implementasikan gubernur termal prediktif berbasis `EXTRA_TEMPERATURE` baterai (histeresis ~38°C) + catat Joule/frame (`CURRENT_NOW × V`) + `GAME_LOADING` state.<br>• Sediakan opsi patch **60 FPS Battle** (`0x56060`) khusus perangkat flagship (Adreno 830). | **Stabilitas sesi panjang (15–30 menit):** p10 FPS naik dari ~11–14 → **~24–28 fps**, *frametime variance* turun drastis, throttling 1,5 GHz tertunda beberapa menit | **Menghilangkan micro-stutter 120 Hz**, membuka **battle 45–60 fps** (atau **720p/1080p 30 fps terkunci**) dengan sustained thermal jauh lebih stabil berkat ADPF/QAPE | **Rendah–Sedang** (perlu QA fisika/animasi/timing skill pada mode 60 fps battle) | **1–2 minggu** | Grafik persentil frametime (`p50`/`p95`/`p99`), log suhu baterai + watt/frame + `big cores: limit MHz` pada uji soak 15 menit. |
| **2.5** | **Persistent `VkPipelineCache` + Pre-warming / `VK_EXT_graphics_pipeline_library` (GPL) & Audit Perbandingan 3 Konteks DCB**<br>• Simpan & muat `VkPipelineCache` + pre-compile ~154 pipeline panas battle saat loading.<br>• Ukur distribusi draw di 3 DCB (`context 0/1/2`) via counter sederhana di `Liverpool::ProcessGraphics` (hanya 1 jam kerja — menjadi gerbang keputusan apakah paralelisasi konteks layak atau tidak!). | **0 ms shader stutter** saat battle dimulai; p1/p10 fps naik tajam di menit pertama | **0 ms shader stutter**; mempercepat boot/masuk battle & memverifikasi apakah `context 1–2` cukup besar untuk diparalelkan | **Rendah** | **1 minggu** | Waktu kompilasi pipeline (log `PipelineCache`), p1 fps 30 detik pertama battle, dan laporan rasio draw `ctx0 : ctx1 : ctx2`. |

**Gerbang Keputusan Akhir Fase 2 (Go / No-Go untuk Fase 3):**
- Ukur ulang setelah Fase 2 selesai:
  - Jika **Poco X6 (Adreno 710)** sudah mencapai **28–30 fps stabil di battle 540p** dan **Snapdragon 8 Elite (Adreno 830)** sudah mencapai **55–60 fps di battle 540p/720p** (atau 1080p 30 fps terkunci), maka **`nDraw native` penuh BUKAN lagi kebutuhan mendesak** — fokus bisa dialihkan ke peningkatan resolusi/kualitas (720p/1080p, bayangan 1024²) atau kestabilan fitur!
  - **Jika** `GpuComm` + `VkRecorder` masih memakan >14–16 ms di X6 (menahan di bawah 30 fps) atau >10–12 ms di SD 8 Elite (menahan di bawah 60 fps), **LANJUT ke Fase 3 (`nDraw native`)**!

---

### Fase 3: Pekerjaan Besar (Hitungan Bulan: 2–5 Bulan)
*Fokus: transformasi struktural menghilangkan jalur PM4/Gnmx sepenuhnya melalui `nDraw native`, membawa B4S-Android ke kelas performa port konsol native sejati (sekelas Unleashed Recompiled / Zelda64Recomp).*

| # | Item Optimasi | Estimasi Gain Adreno 710 (Poco X6) `[Estimasi]` | Estimasi Gain Adreno 830 (SD 8 Elite) `[Estimasi]` | Risiko | Upaya (*Effort*) | Cara Mengukur |
|---|---|---|---|---|---|---|
| **3.1** | **Frontend Vulkan Native `nDraw` (Hook `0xdbf170` di atas GCN→SPIR-V & `TextureCache` yang ada)**<br>• Gantikan penerjemahan `0xdbf170 → Gnmx LCUE → DCB PM4 → GpuComm` dengan perekam Vulkan langsung memakai objek `nDraw` persisten:<br>  – **Pipeline cache by-pointer** pada `(pass, BlendState, DepthStencilState, RasterizerState, InputLayout, primType, RT/DS formats)` → lookup O(1) tanpa hash 300B maupun SRT walk.<br>  – **Persistent descriptor set cache** per `(pass, texture+sampler tuple)` + **Dynamic UBO ring** untuk 12.678 CB binds (0 *shadow-copy* DCB, 0 `NoteHostCopySource`).<br>  – **Pass-level render graph mini:** melihat seluruh daftar datar `sRender` (`+0x8678c0`) *sebelum* merekam Vulkan! Memungkinkan penentuan `LOAD_OP_CLEAR` / `DONT_CARE` / `STORE_OP_NONE` secara **eksak** (bukan heuristik), penggabungan *render pass* optimal, *barrier hoisting*, dan eliminasi penuh ~2–3 ms biaya guest membangun PM4 di thread `rendering`/`renderingSub`.<br>  – **Perekaman paralel langsung dari 3 chunk `sRender`** (menggunakan 3 `VkCommandPool` per thread ke *secondary/segmented primary command buffers* jika statistik `ctx0:ctx1:ctx2` seimbang).<br>• **Verifikasi correctness ala RT64/UnleashedRecomp:** jalankan *differential validator* menggunakan `B4S_NDRAW_DUMP` capture Osaka untuk mencocokkan jumlah draw, target, shader, dan gambar akhir terhadap jalur PM4 sebelum memotong PM4. | **CPU grafis turun dari ~9–11 µs/draw (pasca Fase 2) → ~1,5–3 µs/draw** (~2–4 ms total/frame!) + hapus ~2–3 ms PM4 guest. Hasil: **30 fps terkunci solid** di 540p dengan **suhu & konsumsi daya jauh lebih rendah**, bahkan membuka ruang menaikkan kualitas (**bayangan 1024² atau resolusi 600p–720p** di X6) | **CPU grafis turun ke <0,8–1,5 µs/draw** (~1–2 ms total/frame!). Hasil: **60 fps terkunci di 720p–1080p** (bahkan 1080p + bayangan 1024²/2048² pada 12 MB GMEM Adreno 830!) | **Tinggi** (kompleksitas tinggi: *lifetime* & invalidasi objek `nDraw`, koherensi memori tekstur CPU-write / `uMovie` / `tileSurface`, GS rings, dan edge case di stage/cutscene non-Osaka) | **3–5 bulan-pengembang** (hasil terukur pertama setelah ~6–8 minggu pada satu stage battle) | Uji A/B *drop-in* (`B4S_NDRAW_NATIVE=1` vs `0`) pada capture Osaka + 5 stage/boss/cutscene berbeda: SSIM/PSNR gambar, total CPU grafis (ms/frame), GPU active ms, watt/frame, dan p1/p50/p99 FPS. |
| **3.2** | **Offline / Install-Time Shader Translation (`BasaraShaderPackage` `.spk` → SPIR-V + `VkPipelineCache`)** *(Pelengkap 3.1, pola `XenosRecomp`)*<br>Ekstrak dan terjemahkan shader GCN dari aset `.spk` milik pemain saat instalasi/first-launch sehingga saat gameplay berjalan tidak ada lagi parser GCN/SRT runtime. | Menghilangkan seluruh lonjakan CPU kompilasi shader di stage/efek baru; **RAM lebih hemat** & loading lebih cepat | Sama: **0 stutter permanen** di seluruh game (cutscene, boss, musou baru) & startup lebih cepat | **Sedang** (harus menangani seluruh varian *fetch shader* yang dibuat dinamis per `(VS, InputLayout)`) | **3–5 minggu** | Jumlah kompilasi shader saat gameplay (= 0), p1 fps pada stage yang baru pertama kali dimainkan, dan waktu loading stage. |
| **3.3** | *(Opsional / Bersyarat jika 3.1 tidak diambil)* **Paralelisasi 3 Konteks DCB di Jalur PM4** ([pm4-cpu-path.md §4](pm4-cpu-path.md#L310-L362))<br>Hanya dikerjakan jika pengukuran Item 2.5 menunjukkan `ctx1 + ctx2 ≥ 40%` total draw **dan** tim memutuskan menunda `nDraw native`. | **−25 sampai −40% waktu dinding `GpuComm`** (+2–4 fps jika masih terikat `GpuComm`) | **−20 sampai −35% waktu `GpuComm`** (dampak kecil di 830 karena `GpuComm` sudah ~4–5 ms) | **Sedang–Tinggi** (butuh *barrier-request fixup* serial & keamanan thread `TextureCache`/`BufferCache`) | **3–4 minggu** | `BB_FRAME_STATS=1` (`GPU thread us/draw` & wall time per frame) + uji soak 3 konteks. |

---

## 5. Urutan Rekomendasi Eksekusi (*Recommended Order*)

Alur kerja disusun berdasarkan **rasio dampak per hari kerja tertinggi**, **pengukuran lebih dulu sebelum arsitektur besar**, dan **validasi A/B ketat**:

```mermaid
flowchart TD
    S0["1.1 Verifikasi Fondasi: Big-Core Placement + LABEL_SLEEP + PRESENT=fast + FPS30 (X6)"]
    S1["1.2 Overlap Pipeline: A/B BB_DECODE_COPIES=1 (LAG=1/2) + BB_PM4_* + FAST_COPY/RCPC"]
    S2["1.3 & 1.4 Cegah MaybeSplit + STORE_OP_NONE + A/B Driver (Turnip a8xx vs Qcom 512.800 & TU_DEBUG)"]
    S3["1.5 Preset Game Mobile: --no-water-reflection, --motion-blur simple, shadow -biasfix"]
    G1{"Gate 1 (Akhir Minggu 1): Cek profil simpleperf + BB_GPU_PROFILE + BB_PASS_BREAK_TRACE"}
    S4["2.1 Gabungkan ~100 Tiny Passes (vs 3cd93830) + Clear->LOAD_OP_CLEAR + Shadow Depth DONT_CARE"]
    S5["2.2 Bind-Skip 57% Tex/Sampler + Dynamic UBO Ring CB + Pooled Desc (ramah Qcom) + Cache Pipeline"]
    S6["2.3 Optimasi librecomp.so: Hot/Cold -Os + LDAPR (RCPC) + Elisi TSO Stack"]
    S7["2.4 & 2.5 SwappyVk + ADPF (8 Elite) / Thermal Gov Baterai (X6) + Mode 60fps (8 Elite) + PipelineCache/GPL"]
    G2{"Gate 2 (Akhir Minggu 6): X6 >= 28-30 fps & 8 Elite >= 55-60 fps?"}
    S8["3.1 & 3.2 Bangun nDraw Native Front End (hook 0xdbf170) + Offline SPIR-V Cache"]
    S9["Selesai / Fokus Kualitas: 720p-1080p, Shadow 1024^2, QA Semua Stage & Cutscene"]

    S0 --> S1 --> S2 --> S3 --> G1
    G1 --> S4
    G1 --> S5
    S4 --> S6
    S5 --> S6
    S6 --> S7 --> G2
    G2 -->|"Belum tercapai / Ingin 1080p60 & efisiensi maksimal"| S8
    G2 -->|"Sudah tercapai"| S9
```

**Ringkasan urutan prioritas ketat:**
1. **Hari 1:** Item **1.1** (konfirmasi 4 thread kritis benar-benar berada di core besar — tanpa ini, semua benchmark selanjutnya bias!).
2. **Hari 2–3:** Item **1.2** (`BB_DECODE_COPIES=1` + `BB_PM4_*` + `B4S_FAST_COPY`/`RCPC`) — lonjakan FPS terbesar dan tercepat di *kedua* chipset.
3. **Hari 3–5:** Item **1.3** (stop pass split di `MaybeSplit` + `STORE_OP_NONE`) & **1.4** (`BB_PASS_BREAK_TRACE=1`, `TU_DEBUG` A/B di X6, dan **Turnip `a8xx` vs Qualcomm 512.800** di 8 Elite).
4. **Hari 5–7:** Item **1.5** (A/B preset mobile + finalisasi `-biasfix` bayangan).
5. **Minggu 2–3:** Item **2.1** (hapus ~100 tiny passes + `LOAD_OP_CLEAR`) dan **2.5** (`VkPipelineCache`/GPL + hitung rasio draw `ctx0:ctx1:ctx2`).
6. **Minggu 3–5:** Item **2.2** (bind-skip 57% tekstur+sampler, Dynamic UBO ring buffer untuk 12.678 CB binds, jalur non-push-descriptor ramah Qualcomm) — ini tulang punggung pengurangan biaya CPU grafis.
7. **Minggu 4–6 (paralel):** Item **2.3** (`librecomp.so` hot/cold `-Os` + `LDAPR`/elisi TSO stack) dan **2.4** (`SwappyVk`, ADPF 8 Elite, thermal governor baterai X6, opsi 60 fps battle 8 Elite).
8. **Bulan 2–5 (setelah Gate 2):** Item **3.1** (`nDraw native` front end dengan differential validation) + **3.2** (offline shader translation `.spk`).

---

## 6. Yang Jangan Dilakukan (*What Not To Do*)

Daftar jebakan yang sudah **terbukti gagal atau merugikan** di proyek emulator/driver lain maupun di pengukuran B4S sendiri:

1. **Jangan menulis EOP label lebih awal *tanpa* memverifikasi 3-buffering `CBufferSystem`/DCB atau *tanpa* snapshot decode-time (`BB_DECODE_COPIES=1`).**
   - *Bukti:* Korupsi memori / geometri robek di RSX RPCS3, Yuzu, dan percobaan *2-stage split* B4S sebelumnya `[Terverifikasi: data B4S & riset web]`. Memakai `BB_DECODE_COPIES=1` + `LAG=1` memberi manfaat overlap yang sama dengan keamanan memori deterministik.
2. **Jangan membiarkan `frames in flight` / antrean swapchain tanpa batas keras (>2–3 frame).**
   - *Bukti:* Di Yuzu Android (Des 2023), antrean *async presentation* yang melebihi 6 frame memicu **crash driver Vulkan & input lag parah** `[Terverifikasi: riset web]`. Di B4S sendiri, `BB_FRAMES_AHEAD=3` lebih lambat daripada `2` (17,8 vs 18,9 fps `[Terverifikasi: data B4S]`).
3. **Jangan memaksakan `VK_RENDERING_SUSPENDING_BIT` / `RESUMING_BIT` untuk "menambal" `MaybeSplit`.**
   - *Bukti:* Pada Mesa Turnip (`tu_cmd_buffer.cc`), batas suspend/resume sering memaksa **penonaktifan LRZ** `[Terverifikasi: riset web]`. Solusi yang jauh lebih bersih, cepat, dan aman di Turnip maupun Qualcomm adalah menaikkan ambang batas atau menunda *split* sampai pass besar selesai.
4. **Jangan migrasi prematur ke `VK_EXT_descriptor_buffer` atau mengandalkan `vkCmdPushDescriptorSet` secara membabi-buta di driver proprietary Qualcomm.**
   - *Bukti:* Pengalaman [`doitsujin/dxvk` #3069](https://github.com/doitsujin/dxvk/issues/3069) menunjukkan `vkGetDescriptorEXT` mahal untuk alamat buffer yang berubah tiap draw, dukungan driver Qualcomm tidak merata, dan `vkCmdPushDescriptorSet` berfrekuensi ribuan kali/frame memicu stall CPU di `vulkan.adreno.so` (Yuzu/Vita3K) `[Terverifikasi: riset web]`. **Bind-skipping + Dynamic UBO ring + pooled descriptor set** menang jauh lebih besar dan portabel.
5. **Jangan menurunkan resolusi di bawah 540p (mis. 480p/360p) sambil berharap FPS battle naik signifikan.**
   - *Bukti:* `[Terverifikasi: data B4S]` di [phase3-renderer.md](phase3-renderer.md#L119-L128), **480p tidak lebih cepat dari 540p** di battle (~1.200–1.600 draw) karena pembatas utamanya adalah biaya per-draw & sinkronisasi, bukan jumlah piksel.
6. **Jangan menghabiskan waktu di Poco X6 untuk mengutak-atik ADPF / `AThermal_getThermalHeadroom` / `SustainedPerformanceMode` / `uclamp` (`sched_setattr`).**
   - *Bukti:* `[Terverifikasi: data B4S]` di [thermal-hyperos.md](thermal-hyperos.md) & [big-core-placement.md](big-core-placement.md), HyperOS/7s Gen 2 menolak ADPF, mengembalikan `NaN` pada headroom, dan kernel Android menolak `uclamp` (`EPERM` tanpa `CAP_SYS_NICE`). Gunakan ADPF di **Snapdragon 8 Elite**, dan gunakan gubernur suhu baterai + `B4S_PLACE_RECHECK` di Poco X6.
7. **Jangan membiarkan menu / transisi berjalan *uncapped* (tanpa cap FPS) pada perangkat yang terbatas termal seperti Poco X6.**
   - *Bukti:* Budget daya CPU+GPU dibagi bersama ([Sahin et al.](https://www.bu.edu/peaclab/files/2015/05/sahin_ESL15.pdf), studi [Netmarble](https://developer.android.com/stories/games/netmarble-got-adpf) & [Lineage W](https://developer.android.com/stories/games/lineagew-adpf) `[Terverifikasi: riset web]`). Menu uncapped memanaskan SoC lebih cepat sehingga clock A78 langsung jatuh ke 1,5 GHz saat battle dimulai.
8. **Jangan menulis ulang parser PM4 dengan mikro-optimasi berbulan-bulan atau langsung melompat ke `nDraw native` penuh tanpa fase *penghapusan duplikat/caching* (Fase 2) & tanpa *differential validator*.**
   - *Bukti:* Parsing PM4 hanya ~2,5% waktu `GpuComm` ([pm4-cpu-path.md](pm4-cpu-path.md#L332)), sedangkan mikro-optimasi per-draw yang sudah dicoba di §2.9 hanya memangkas 10–12% (2–3 µs/draw). Sebaliknya, menulis ulang seluruh renderer dari nol tanpa *validator* berisiko 4–6 bulan regresi visual seperti kelemahan `Fast3D` dibanding `RT64`.
9. **Jangan melakukan *fine-grained multithreading* pemanggilan Vulkan ke satu driver Qualcomm proprietary yang penuh *internal lock* tanpa memverifikasi pembagian beban draw (`ctx0:ctx1:ctx2`).**
   - *Bukti:* Jika `ctx0` berisi 70–80% draw (hukum Amdahl), atau jika `vulkan.adreno.so` mengalami *lock contention* pada `vkEndCommandBuffer`/`vkQueueSubmit`, paralelisasi 3 konteks justru menambah overhead sinkronisasi dan bug *cross-context image layout*. Selalu ukur rasio draw dulu (Item 2.5)!

---

## 7. Sumber & Referensi

### A. Dokumentasi Resmi Driver, Vulkan, & Android
1. **Qualcomm — Adreno GPU Best Practices (FlexRender, GMEM, Subpasses, Load/Store, Pipeline Cache):** https://docs.qualcomm.com/bundle/publicresource/topics/80-p2484-5/Adreno_GPU_Best_Practices.html
2. **Qualcomm — Google ADPF & Qualcomm Adaptive Performance Engine (QAPE):** https://docs.qualcomm.com/doc/80-PK177-134/topic/google_adpf_and_qape.html
3. **Khronos Group / Arm — Vulkan-Samples Performance Best Practices:**
   - Render Passes: https://github.com/KhronosGroup/Vulkan-Samples/blob/main/samples/performance/render_passes/README.adoc
   - Descriptor Management: https://github.com/KhronosGroup/Vulkan-Samples/blob/main/samples/performance/descriptor_management/README.adoc
   - Pipeline Cache: https://github.com/KhronosGroup/Vulkan-Samples/blob/main/samples/performance/pipeline_cache/README.adoc
   - Command Buffer Usage: https://github.com/KhronosGroup/Vulkan-Samples/blob/main/samples/performance/command_buffer_usage/README.adoc
   - Dynamic Rendering: https://github.com/KhronosGroup/Vulkan-Samples/blob/main/samples/extensions/dynamic_rendering/README.adoc
4. **Igalia / Mesa Turnip Technical Blogs (LRZ, Dynamic Rendering, Evolusi Adreno/Turnip):**
   - Danylo Piliaiev (2026-09-21), *Turnip's evolution over the years, supporting flat-screen and VR games*: https://blogs.igalia.com/dpiliaiev/2026/09/21/turnip-evolution/
   - Danylo Piliaiev (2022-09-21), *Turnip now exposes Vulkan 1.3* (`VK_KHR_dynamic_rendering` di GPU tiler): https://blogs.igalia.com/dpiliaiev/2022/09/21/turnip-now-exposes-vulkan-13/
   - Danylo Piliaiev (2022-07-13), *Low-resolution-Z on Adreno GPUs*: https://blogs.igalia.com/dpiliaiev/2022/07/13/lrz-adreno/
   - Samuel Iglesias Gonsálvez (2021-04-19), *Low Resolution Z Buffer support on Turnip*: https://blogs.igalia.com/siglesias/2021/04/19/low-resolution-z-buffer-support-on-turnip/
   - Mesa GitLab (Freedreno / Turnip, termasuk isu Adreno a710 & dukungan a8xx): https://gitlab.freedesktop.org/mesa/mesa
5. **Android Developers — Frame Pacing (Swappy), ADPF, Thermal & Game Mode:**
   - Android Frame Pacing Library (Swappy): https://developer.android.com/games/sdk/frame-pacing
   - Android Dynamic Performance Framework (ADPF): https://developer.android.com/games/optimize/adpf
   - Game Mode API & Interventions: https://developer.android.com/games/optimize/adpf/gamemode/gamemode-api
   - AOSP Performance Boost for Games & Cgroups: https://source.android.com/docs/core/perf/boost dan https://source.android.com/docs/core/perf/cgroups
   - Studi Kasus ADPF — Netmarble (*Game of Thrones*) & NCSoft (*Lineage W*): https://developer.android.com/stories/games/netmarble-got-adpf dan https://developer.android.com/stories/games/lineagew-adpf
6. **Riset Akademik Manajemen Termal Mobile:**
   - Sahin et al. (IEEE ESL 2015), *Just Enough is More: Achieving Sustainable Performance in Mobile Devices under Thermal Limitations*: https://www.bu.edu/peaclab/files/2015/05/sahin_ESL15.pdf

### B. Proyek Emulator, Translasi Vulkan, & Static Recompilation
7. **Emulator / Port PS4 & Android:**
   - shadPS4 (upstream & PR optimasi `buffer_cache`/`texture_cache`/readbacks): https://github.com/shadps4-emu/shadPS4
   - shadps4-arm64 (fork Android/ARM64): https://github.com/zenithblue-oss/shadps4-arm64
   - Obliteration (kernel PS4 Rust untuk PC/macOS): https://github.com/obhq/obliteration
   - RPCSX-UI-Android: https://github.com/RPCSX/rpcsx-ui-android
   - basara4-native-pc (referensi port PC MT Framework B4S): https://github.com/razzconnect/basara4-native-pc
8. **Static Recompilation & Native Renderers:**
   - Zelda64Recomp & N64Recomp: https://github.com/Zelda64Recomp/Zelda64Recomp dan https://github.com/linkzenic/Zelda64Recomp-Android
   - RT64 (Darío Samo — renderer N64 akurat + ubershaders + HFR): https://github.com/rt64/rt64
   - XenonRecomp & Unleashed Recompiled: https://github.com/hedge-dev/XenonRecomp dan https://github.com/hedge-dev/UnleashedRecomp
   - Plume RHI (Vulkan/D3D12/Metal tipis untuk proyek recomp): https://github.com/renderbag/plume
   - ReXGlue SDK & ReGPU (jalur Xenos ring buffer): https://github.com/rexglue/rexglue-sdk dan https://github.com/zer0ducksgiven/ReGPU
   - ps3recomp: https://github.com/ps3recomp/ps3recomp
9. **Pelajaran Emulator & Translasi Vulkan (DXVK, Yuzu, Dolphin, RPCS3):**
   - DXVK & analisis biaya `VK_EXT_descriptor_buffer` / `VK_KHR_push_descriptor` (Issue #3069): https://github.com/doitsujin/dxvk dan https://github.com/doitsujin/dxvk/issues/3069
   - Yuzu Progress Report Nov 2023 (NCE Android) & Des 2023 (Async Presentation & batas 6 frame swapchain Android): https://yuzu-mirror.github.io/entry/yuzu-progress-report-nov-2023 dan https://yuzu-mirror.github.io/entry/yuzu-progress-report-dec-2023
   - Dolphin Emulator — *Ubershaders: A Ridiculous Solution to an Impossible Problem*: https://dolphin-emu.org/blog/2017/07/30/ubershaders/
   - RPCS3 (manajemen RSX FIFO & sinkronisasi): https://github.com/RPCS3/rpcs3

### C. Pengukuran & Audit Internal B4S-Android yang Dirujuk
- [adreno-tbr-audit.md](adreno-tbr-audit.md) — audit render pass Adreno 710/Turnip, biaya GMEM, `MaybeSplit`, dan ~100 tiny passes `vs 3cd93830`.
- [pm4-cpu-path.md](pm4-cpu-path.md) — profil `GpuComm`, `BB_PM4_*`, desain `BB_DECODE_COPIES=1` + `LAG`, dan rancangan 3 konteks DCB.
- [ndraw-native-feasibility.md](ndraw-native-feasibility.md) — pemetaan `0xdbf170`, objek persisten vs *frame-memory* `frame % 3`, dan *shadow decoder*.
- [label-wait-sleep.md](label-wait-sleep.md) — patch `B4S_LABEL_SLEEP` (4 situs spin-loop EOP).
- [big-core-placement.md](big-core-placement.md) & [thermal-hyperos.md](thermal-hyperos.md) — perilaku cpuset `top-app`, penolakan ADPF HyperOS/7s Gen 2, dan profil throttling 2,4 → 1,5 GHz.
- [mobile-preset.md](mobile-preset.md), [phase3-renderer.md](phase3-renderer.md), & [static-recomp-progress.md](static-recomp-progress.md) — patch preset game, `sMain` 30 fps vs `B4S_DELTA_LIMIT`, `BB_FRAMES_AHEAD=2`, `B4S_PRESENT=fast`, dan hasil battle `librecomp.so` all6b.
