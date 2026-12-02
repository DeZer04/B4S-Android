Berikut ulasan teknis (*second opinion*) untuk pekerjaan performa B4S-Android per 2026-12-02, berdasarkan audit read-only terhadap dokumen riset, kode renderer/lifter, serta log ponsel terbaru. Semua perkiraan dampak ditandai dengan **`[Estimasi]`**.

---

## Temuan Kritis dari Kode & Log (Wajib Dibereskan Lebih Dulu)

Sebelum masuk ke lima pertanyaan utama, ada **dua bottleneck tersembunyi** dan **satu isu validitas benchmark** yang terungkap langsung dari kode dan log battle Poco X6:

1. **`Scheduler::submit_mutex` ditahan sepanjang `vkQueuePresentKHR` — memblokir `bb:VkRecorder` selama 24,44 ms/frame!**
   - Di [vk_presenter.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp#L1154-L1173), `Presenter::Present` mengunci `Scheduler::submit_mutex` selama seluruh eksekusi `swapchain.Present()` (`vkQueuePresentKHR`). Karena [vk_instance.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp#L463-L468) dan [L762-L763](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp#L762-L763) hanya membuat 1 `VkQueue` (`graphics_queue == present_queue`), `Scheduler::SubmitAsync` pada `bb:VkRecorder` ([vk_scheduler.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L1422-L1453)) harus mengantre mutex yang sama.
   - Bukti keras pada [20261202-man2/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man2/game.log#L26329) (battle, 1.413 draw/frame):
     - `presenter: present 53.93 ms (max 65.81)`
     - `Submit: queue lock 24.44 ms, vkQueueSubmit 0.57 ms`
     - `recording thread: commands 21.7 ms, ordered tasks 25.3 ms (submissions 25.2 ms)`
   - **Artinya:** `bb:VkRecorder` tidur menunggu mutex **lebih lama daripada seluruh waktu merekam command Vulkan-nya sendiri**! Ini juga menjelaskan anomali `BB_DECODE_COPIES=1` di `el2-b1` (`blocked: recorder 24–34%` padahal CPU `bb:VkRecorder` hanya ~27%): recorder bukan kehabisan CPU, melainkan tersandera `submit_mutex` saat `vkQueuePresentKHR` memblokir di FIFO/SurfaceFlinger/pacing!
   - **Aksi cepat:** Cek `queueCount` pada graphics family di Turnip dan Qualcomm 512.800 — jika `>= 2`, pisahkan `present_queue = device->getQueue(family, 1)` sehingga `vkQueuePresentKHR` tidak butuh `submit_mutex`. Jika `queueCount == 1` (umum di Turnip), uji `B4S_PRESENT_MODE=mailbox` / `fifo_relaxed` (sudah tersedia di [vk_swapchain.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp#L534-L550)) atau pindahkan `PacedPresentTime` + pacing sleep ke luar `submit_mutex`, serta pastikan `WaitSubmitted()` tidak terjepit di belakang `vkQueuePresentKHR` frame sebelumnya.

2. **`BB_BREADCRUMBS` aktif secara default → 2.800–4.800× `vkCmdWriteBufferMarkerAMD(BOTTOM_OF_PIPE)` per frame!**
   - [vk_breadcrumbs.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_breadcrumbs.cpp#L59-L95) menyalakan GPU breadcrumbs secara default bila driver mendukung `VK_AMD_buffer_marker` (Turnip mendukungnya, [vk_instance.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp#L314)).
   - Bukti pada [20261202-man2/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man2/game.log#L26339): `GPU breadcrumbs: stream 0 (rasterizer) 7173052 noted, 0 unfinished`.
   - Setiap draw dan dispatch masuk ke `RecordCrumb` ([vk_scheduler.h](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.h#L896-L908)) yang merekam **dua** panggilan `cmdbuf.writeBufferMarkerAMD(eBottomOfPipe, ...)` ([vk_breadcrumbs.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_breadcrumbs.cpp#L252-L258)) — sebelum dan sesudah draw! Ini menambah **~2.800–4.800 Vulkan API call/frame** pada `bb:VkRecorder` sekaligus menyuntikkan paket event `BOTTOM_OF_PIPE` pada setiap draw di command stream Turnip. **Uji `BB_BREADCRUMBS=0` segera** (terutama untuk build performa/benchmark).

3. **Kontaminasi benchmark A/B `el2-b1` (`BB_DECODE_COPIES=1`):**
   - Pada [20261202-man2/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man2/game.log#L11) (dan L38, L89, L225), big-core pinning gagal (`sched_setaffinity(4-7): Operation not permitted`). Di [20261202-earlylabel2-ab.txt](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-earlylabel2-ab.txt), run `el2-b1` tercekik thermal di **1344–1567 MHz** dengan `bb:VkRecorder` hanya 63% di big core (vs `el2-c` di **1901 MHz**), namun tetap sempat mencapai **20,6 FPS** di window stabil. Jadi kesimpulan bahwa `BB_DECODE_COPIES=1` lebih lambat belum valid sampai diuji ulang tanpa `submit_mutex` stall dan pada frekuensi CPU yang setara.

---

## 1. Korupsi `BB_EARLY_LABEL` & Alternatif Overlap

### A. Akar Masalah yang Terkonfirmasi + Penyebab Lain di MT Framework

Pembaruan terbaru di [ndraw-native-feasibility.md](file:///F:/basara_work/B4S-Android/docs/research/ndraw-native-feasibility.md) §12.9 dan simulasi [early_label_sim.py](file:///F:/basara_work/B4S-Android/tools/ndraw/test/early_label_sim.py) sebenarnya sudah mengonfirmasi secara matematis mengapa kedua versi `BB_EARLY_LABEL` gagal:

- Di loop utama `0x13f0`, iterasi `k` menjalankan 3 tahap secara bersamaan: `sRender::render(k)` menulis ke **slot `k % 3`**, render threads membangun command buffer `D(k-1)` dari **slot `(k-1) % 3`** (dan menempelkan **label `k`** di `0xdbf800`), sementara GPU mengeksekusi `D(k-2)` yang membaca **slot `(k-2) % 3`**.
- Artinya, **`D(j)` membaca slot `j % 3` dan membawa label `j+1`**, lalu `render(j+3)` **langsung menimpa slot `j % 3` segera setelah `present(j+2)` melihat label `j+1` — yaitu label milik `D(j)` sendiri!**
- **Kesimpulan krusial:** Triple-buffering `frame % 3` sudah **100% habis terpakai** oleh pipeline 3-tahap internal MT Framework. **Sisa margin keamanan di luar label `D(j)` adalah 0 frame.** Itulah sebabnya deferring slot milik `D(j)` merusak 119.149 copy di simulasi, sedangkan aturan `(L+1) % 3` menghasilkan 0% early (karena tidak ada copy rotating `D(j)` yang tinggal di `(L+1) % 3`).

Selain kehabisan margin slot `frame % 3` tersebut, ada **lima penyebab lain** di MT Framework / B4S yang membuat deferred host copy membaca memori yang sudah ditimpa:

1. **Tekstur dinamis & CB persisten yang dimutasi in-place oleh CPU:** Log `Image write sites` di [20261202-man1/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man1/game.log) dan [20261202-man2/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man2/game.log) menunjukkan 4 tekstur `768×64` (`0x104601d800`..`0x104625db00`, fmt 109 tile 8) ditulis 30–52×/window langsung dari `librecomp.so+0x40065e8`, ditambah `uMovie`, UI, dan ~46% constant buffer persisten yang ditulis ulang di alamat sama.
2. **Struktur double-buffered (kedalaman 2, bukan 3):** `GfxContexts` dan `CBufferSystem` (`+0x11008a0`) hanya ber-depth 2, sehingga pelepasan label lebih awal langsung mengizinkan CPU menimpa separuh buffer yang masih dibaca recorder.
3. **Deferred release pasca-label (`0xd17950` / `0xd10110`):** Dipicu dari `present` segera setelah label terbaca; VB/IB dinamis atau sementara yang dibebaskan dapat langsung dialokasi ulang oleh allocator game sebelum recorder sempat menyalinnya.
4. **Update asinkron di luar loop frame (`CommandCacheUpdateThread` & referensi lintas-frame):** Data history/matriks frame sebelumnya atau cache command yang di-update oleh thread terpisah tidak tunduk pada nomor slot `frame % 3`.
5. **Risiko kemajuan `host_copy_sources_done` lebih awal ([vk_scheduler.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L724)):** Jika mekanisme deferred copy memajukan batas `host_copy_sources_done = boundary_source` sementara copy lain pada halaman yang beririsan masih tertunda, `WaitHostCopiesFor` bisa gagal menunggu copy yang sebenarnya masih aktif.

### B. Bagaimana Emulator Lain Membuat Early Fence / Overlap Aman?

Emulator konsol modern (RPCS3, Dolphin, Yuzu/Ryujinx, PCSX2) **tidak pernah** merilis EOP/fence guest lebih awal sambil membiarkan backend membaca langsung RAM guest tanpa proteksi:
- **Snapshot/Staging saat Decode (paling umum untuk data dinamis kecil):** Menyalin CB/VB/IB dinamis ke staging ring buffer *sebelum* memberi sinyal EOP/fence ke guest CPU (seperti FIFO ring di Dolphin atau staging upload di RPCS3/Yuzu), lalu membiarkan backend Vulkan mengonsumsi ring tersebut secara asinkron.
- **Page-Protection Copy-on-Write (`mprotect` / `userfaultfd` / `SIGSEGV`):** Hanya aman bila halaman guest diproteksi `PROT_READ` sampai copy selesai, lalu signal handler men-stall guest thread atau melakukan snapshot halaman sebelum mengizinkan write (strategi buffer cache Yuzu/RPCS3). Di Android ARM64, ini **tidak cocok** untuk `frame % 3` heap karena akan memicu ribuan `mprotect` + TLB shootdown + fault per frame di thread game.
- **Host-side Frame-in-Flight (2–3 frame) di belakang staging ring:** Overlap CPU↔GPU dicapai dengan membiarkan guest mulai frame `k+1` **setelah** data dinamis frame `k` aman di staging ring milik host — bukan dengan membiarkan recorder menyentuh RAM guest secara rasial.

### C. Rekomendasi Konkret: Tinggalkan `BB_EARLY_LABEL`

**Ya, hentikan `BB_EARLY_LABEL` sepenuhnya.** Tanpa memori slot ke-4 di sisi game (tidak realistis di-patch tanpa merombak allocator MT Framework), early label tanpa snapshot secara fundamental tidak aman.

Jangan pula memakai **GPU-side copy via BDA (`bufferDeviceAddress`)** untuk memecahkan masalah ini:
1. GPU copy yang membaca RAM guest *tetap* race terhadap CPU yang menimpa memori setelah early label dilepas — kecuali RAM guest itu disalin dulu ke staging oleh CPU (yang berarti kembali ke snapshot CPU).
2. Di Android/Adreno, mengekspos sembarang `mmap` guest ke BDA terbentur absennya `VK_EXT_external_memory_host` yang andal serta masalah cache coherency pada UMA non-coherent.

**Skema overlap yang tepat (nol race, memanfaatkan kode yang sudah ada):**
1. **Bereskan dulu `submit_mutex` + `BB_TBR_HOIST` + `BB_BREADCRUMBS=0`.** Perhatikan di [20261202-man2/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man2/game.log#L26336): `decode-time snapshots` membengkak ke **14,8 MB/frame (4,83 ms)** sebagian besar karena 243 copy VB penuh (**2,3+ MB**) dan ribuan CB duplikat! Setelah `BB_TBR_HOIST` hanya menyalin slice vertex yang terpakai, volume copy turun tajam.
2. **Uji A/B dua jalur aman yang sudah tersedia:**
   - **Jalur A — `PoolSmallCopies=0` (toggle `524288`):** Memindahkan memcpy kecil ke worker thread `BbCopy` secara paralel sehingga **tidak membebani `GpuComm` maupun `bb:VkRecorder`**, sambil tetap menunggu copy selesai sebelum label.
   - **Jalur B — `BB_DECODE_COPIES=1` (+ `LAG=2`) yang dirampingkan:** Snapshot di decode thread, *ditambah* deduplikasi hash/alamat-generasi untuk CB persisten (yang ~46% volumenya dan sering identik antar draw/frame) sehingga total snapshot turun dari ~11–14,8 MB ke `[Estimasi]` **~3–5 MB/frame (~1,2–1,8 ms di big core)**. Dengan `submit_mutex` sudah dibereskan, decode dapat langsung merilis label dan tumpang-tindih penuh dengan `bb:VkRecorder` + GPU (2 frame in-flight aman).

---

## 2. 173–189 Render Pass Break akibat Buffer Copy (Tiled GPU / Adreno)

Data [20261202-man1/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man1/game.log#L60495-L60498) bahkan lebih ekstrem: **292,5 render pass/frame**, dengan **188,6 break/frame** berasal dari `buffer copy` di tengah pass `960×540`! Akar masalahnya sudah tepat teridentifikasi di [buffer_cache.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp#L1081): `nDraw` (`0xdc0dd0`) menyetel ukuran `V#` VB dinamis sampai ujung buffer 4 MB (`> 128 KiB STREAM_THRESHOLD`), sehingga `ObtainBuffer` gagal masuk `stream_buffer` dan jatuh ke `SynchronizeMemory` → `runtime.CopyBuffer` → `scheduler.EndRendering(BufferCopy)`.

### A. Perbandingan 4 Strategi Upload Per-Draw di Vulkan pada Tiled GPU

| Strategi | Pecah Render Pass? | Cocok untuk B4S di Adreno? | Catatan Teknis |
|---|---|---|---|
| **1. Persistent-mapped Stream Ring (`DEVICE_LOCAL \| HOST_VISIBLE`) dibaca langsung oleh IA/Shader** | **Tidak (0 break)** | **PILIHAN #1 (Terbaik)** | Pada UMA Adreno, GPU membaca langsung dari ring tanpa `vkCmdCopyBuffer` maupun barrier eksplisit (memanfaatkan *Vulkan Spec §7.9 Host Write Ordering Guarantees*: host write yang di-flush sebelum `vkQueueSubmit` otomatis terlihat oleh GPU). Ini persis konsep `BB_TBR_HOIST` (`ObtainReadPart`). |
| **2. Prologue Command Buffer (Copy-before-pass batching)** | **Tidak (0 break)** | **PILIHAN #2 (Pelengkap wajib untuk >128 KiB & tekstur)** | Rekam seluruh `vkCmdCopyBuffer` dan `vkCmdCopyBufferToImage` (termasuk 4× tekstur dinamis `768×64` yang menyebabkan 3,3 image-barrier break/frame) ke command buffer prolog terpisah yang dieksekusi tepat sebelum `render_cmdbuf` (aman selama sumber upload read-only di pass tsb.). |
| **3. `vkCmdUpdateBuffer`** | **YA (Ilegal di dalam pass!)** | **HINDARI** | Melanggar `VUID-vkCmdUpdateBuffer-renderpass`, batas 64 KiB, alignment 4B, dan menggemukkan command stream karena data disalin inline ke ring perintah. |
| **4. Push Constants** | **Tidak** | **Hanya data ≤128 B** | Batas jaminan spec 128 B (Adreno 128–256 B) dan sudah terisi oleh `Shader::PushData` ([vk_graphics_pipeline.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp#L45-L49)). Tidak bisa menggantikan 1,8–3,2 MB CB/VB. |

### B. Audit Cepat Edge-Case pada `BB_TBR_HOIST` yang Sedang Ditulis

Dari pembacaan [vk_rasterizer.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp#L2835-L2856) dan [buffer_cache.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp#L1153-L1196), perhatikan **3 celah penting** sebelum di-benchmark:

1. **Bug wraparound `if (dest >= lo)` di [buffer_cache.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp#L1170):**
   - `ObtainReadPart` mengembalikan `{&stream_buffer, dest - lo}` hanya jika `dest >= lo`. Pada VB dinamis 4 MB, nilai `lo` (`base_vertex * stride`) sering 1–3 MB. Setiap kali kursor ring `stream_buffer` baru saja wrap ke awal (`dest < lo`), kondisi ini **gagal** dan diam-diam jatuh kembali ke arena `SynchronizeMemory` → memecah render pass lagi!
   - **Perbaikan konkret:** Bila seluruh vertex stream `eVertex` memakai `range->first` yang sama, bind pada offset `dest` (bukan `dest - lo`) lalu kurangi `vertexOffset`/`firstVertex` pada draw call sebesar `range->first`; atau pastikan `stream_buffer` memajukan kursor ke minimal `lo` (dibatasi `max_vb_offset`) saat wrap.
2. **Atribut instanced (`eInstance`) & ukuran elemen `+ 16` ([vk_rasterizer.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp#L2836-L2842)):**
   - Baris 2836 melewati binding dengan `inputRate != eVertex`. Pastikan tidak ada instanced dynamic VB yang masih memicu break (periksa rincian baru `pass_uploads: vertex / index / shader buffers` dari [vk_scheduler.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L430) yang belum ada di log `man1`).
   - Rumus `hi = min(size, range->second * stride + 16)` aman karena `GetVertexInputs` memecah tiap atribut ke `offset = 0` ([vk_graphics_pipeline.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp#L465)), namun pastikan `format_size` tidak pernah >16 byte (mis. `R64G64B64A64` / matriks — jarang, tapi bagus diberi guard `std::max<u64>(stride, 16)`).
3. **Upload >128 KiB / IB / Shader Buffer:** Jika setelah `BB_TBR_HOIST` masih tersisa >10–15 pass break/frame dari `pass_uploads`, langsung tambahkan **prologue command buffer** (atau naikkan `STREAM_THRESHOLD` ke 256–512 KiB khusus untuk slice VB/IB dinamis pada ring 128 MB yang sudah ada).

### C. Jebakan Khusus Turnip vs Driver Qualcomm Proprietary (512.800)

- **Tipe Memori `stream_buffer` (Write-Combining vs Cached):** Pastikan VMA mengalokasikan `stream_buffer` di tipe memori `DEVICE_LOCAL | HOST_VISIBLE`. Pada memori uncached/write-combining (`HOST_COHERENT`), setiap operasi atomik `seq_cst` (`STLR`/`LDAR`) menguras WC buffer — inilah sebabnya `BB_REC_NOTIFY=1` sangat penting bersama `BB_TBR_HOIST`. Pada Qualcomm proprietary, bandingkan juga performa `HOST_CACHED` + satu kali `vmaFlushAllocation` per submit vs WC untuk ratusan slice kecil tersebar.
- **Validasi Offset & `robustBufferAccess` di Qualcomm 512.800:** Trik `{&stream_buffer, dest - lo}` membuat pointer binding awal menunjuk ke area ring milik draw terdahulu (walaupun hanya `[dest, dest + slice)` yang di-fetch). Di Qualcomm proprietary, jika memakai `vkCmdBindVertexBuffers2` dengan `pSizes = hi` dan `robustBufferAccess`/`robustBufferAccess2`, pastikan tidak pernah ada `offset + size > ring_size` dan tidak memicu stall/validasi driver — pendekatan rebase `vertexOffset` di atas menghilangkan risiko ini sepenuhnya.
- **UBO vs SSBO untuk Constant Buffer di Adreno:** Saat ini [vk_graphics_pipeline.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp#L517) dan [vk_rasterizer.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp#L3409) mengikat **seluruh constant buffer sebagai `eStorageBuffer` (SSBO)**. Berdasarkan Qualcomm Adreno Best Practices dan arsitektur `ir3` Turnip, `eUniformBuffer` / `eUniformBufferDynamic` (≤64 KiB) memanfaatkan jalur constant RAM / preamble preload (`ldc`) yang jauh lebih hemat bandwidth dan L1/L2 cache dibanding SSBO. Pertimbangkan jalur UBO untuk CB read-only kecil pada fase optimasi shader/descriptor berikutnya.
- **Jebakan Turnip (LRZ & GMEM):** Jangan mencoba menggunakan `VK_RENDERING_SUSPENDING_BIT` untuk membungkus buffer copy (mematikan LRZ di Turnip, sesuai [adreno-tbr-audit.md](file:///F:/basara_work/B4S-Android/docs/research/adreno-tbr-audit.md)). Selain itu, saat menguji `BB_TBR_STORE=1` (`STORE_OP_NONE`), wajib verifikasi visual + performa terhadap interaksi LRZ/depth di Turnip.

---

## 3. Vulkan Recording Thread (`bb:VkRecorder`) di Adreno

### A. Urutan Penyebab Dominasi di Adreno (Turnip & Qualcomm 512.800)

1. **Stall non-CPU terlebih dahulu (Temuan Kritis):**
   - **Lock `submit_mutex` (24,44 ms/frame di Poco X6 `man2`):** Wajib dicek di **Snapdragon 8 Elite** juga melalui baris log `Submit:` (`BB_FRAME_STATS=1`). Sangat mungkin sebagian besar bottleneck `bb:VkRecorder` di 8 Elite berasal dari `vkQueuePresentKHR` yang memegang mutex ini!
   - **`BB_BREADCRUMBS=0`:** Menghilangkan 2.800–4.800 `vkCmdWriteBufferMarkerAMD` per frame pada driver yang mendukungnya (Turnip).
2. **`vkCmdPushDescriptorSetKHR` & `vkCmdPushConstants` di SETIAP draw (Dominan di Qualcomm Proprietary!):**
   - Di [vk_pipeline_common.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_common.cpp#L33-L118), **setiap draw** (1.400–2.400/frame) memanggil `pushConstants` dan `pushDescriptorSetKHR` yang menuliskan ulang semua buffer, sampled image, dan sampler (~15–20 descriptor × ~1.600 draw = **25.000–35.000 descriptor write/frame**).
   - Padahal [ndraw-native-design.md](file:///F:/basara_work/B4S-Android/docs/research/ndraw-native-design.md) §1 sudah membuktikan **61% draw memiliki tekstur+sampler identik, 28% CB identik, dan 18% seluruhnya identik**.
   - Pada `vulkan.adreno.so` (Qualcomm proprietary 512.800), `vkCmdPushDescriptorSetKHR` dengan banyak binding (~15–20) jauh lebih berat di CPU driver daripada Turnip karena penyalinan/patching tabel descriptor internal di setiap draw.
3. **Ledakan API call akibat 173–189 pass break + state dinamis redundan:**
   - Menghapus 173–189 pass break sekaligus membuang **~550–750 Vulkan call/frame** (`EndRendering`, `CopyBuffer`, `PipelineBarrier2`, `BeginRendering`) dari `bb:VkRecorder`!
   - `vkCmdSetVertexInputEXT` dipanggil 1.413×/frame (`0 skipped` di `man2` karena `BB_REC_DEDUP` belum aktif) — di driver Qualcomm proprietary, `VK_EXT_vertex_input_dynamic_state` relatif mahal; mengaktifkan `BB_REC_DEDUP=1` langsung memangkasnya ~50%.
   - Cek juga state dinamis lain (viewport, scissor, blend constants, stencil, depth bounds, color write mask) agar semua di-dedup per command buffer epoch.
4. **Overhead closure virtual `RecordChunk` ([vk_scheduler.h](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.h#L686-L695)):**
   - Setiap perintah Vulkan dibungkus objek polimorfik (`CommandBase::Execute()` + virtual destructor) dalam linked-list chunk 128 KiB (~10.000–15.000 indirect call + pointer chase per frame). Mengubahnya menjadi **flat tagged-opcode POD stream** (switch/dispatch tanpa vtable maupun destructor) memangkas biaya CPU `libmain` secara bersih.

### B. Mana yang Memberi Kemenangan Terbesar?

1. **Strategi Descriptor (Kemenangan terbesar jangka pendek–menengah, khususnya di 8 Elite / Qualcomm 512.800):**
   - **Fase 1 (1–2 hari, nol perubahan shader):** Deduplikasi `pushConstants` dan `pushDescriptorSetKHR` di `bb:VkRecorder` per command buffer (bandingkan `layout` + byte `push_data` / `writes` terhadap panggilan terakhir; langsung buang ~18% push descriptor penuh dan mayoritas `pushConstants`).
   - **Fase 2 (3–4 hari, dampak besar di Qualcomm):** **Pisahkan Set 0 (Texture+Sampler, di-cache via `VkDescriptorSet` pooled berdasarkan hash `TextureSet`) dan Set 1 (Buffer via Push Descriptor atau `UNIFORM_BUFFER_DYNAMIC` / `STORAGE_BUFFER_DYNAMIC`)**, atau gunakan **`vkUpdateDescriptorSetWithTemplate`** untuk descriptor set yang di-cache. Karena 61% draw tidak mengganti tekstur/sampler, 61% draw hanya perlu mengikat buffer (~3–6 binding) tanpa menulis ulang 10–14 descriptor tekstur/sampler! `[Estimasi]` memangkas waktu CPU driver `bb:VkRecorder` **20–35%** di Qualcomm 512.800.
2. **Pengurangan jumlah state & pass calls (`BB_TBR_HOIST` + `BB_REC_DEDUP` + `BB_REC_NOTIFY` + `B4S_FAST_COPY`):** Sudah dibangun atau tinggal diselesaikan — rasio usaha-terhadap-hasil tertinggi.
3. **JANGAN pakai Secondary Command Buffers / multi-thread recorder (`BB_VK_RECORD_THREADS > 1`) untuk saat ini:**
   - Pada Adreno (terutama driver Qualcomm proprietary), secondary command buffer di dalam render pass menambah overhead `vkCmdExecuteCommands`, mereset seluruh dynamic state di setiap batas secondary, rentan lock contention internal driver Qualcomm, dan sulit menjamin state handoff (terbukti sudah bermasalah di [vk_scheduler.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L129-L132)). Pangkas dulu jumlah API call per draw 2–3× di 1 thread recorder; di 8 Elite satu big core Oryon sudah jauh lebih dari cukup jika API call-nya ramping.

---

## 4. Crash `all7d` di `g_22690` (Job System, `unit_id < 100` → kategori `0x32` → indeks `-1`)

### A. Mengapa `g_22690` Sesuai Semantik x86 Belum Membebaskan `all7d`

Ada **tiga hipotesis** yang sama-sama masuk akal:
1. **Bug `--exit-flags auto` pada *caller* atau *producer* (bukan di `g_22690`):** Jika fungsi hulu (dispatcher job, unit spawner/despawner, atau guard check sebelum masuk `g_22690`) mengalami flag yang terbuang di batas call/return, ia dapat melewati pengecekan validitas atau menulis `unit_id` korup — lalu `g_22690` yang 100% akurat tetap crash membaca indeks `-1`. Dari audit singkat [lift.py](file:///F:/basara_work/B4S-Android/tools/recomp/lifter/lift.py#L104-L185) dan [L483-L514](file:///F:/basara_work/B4S-Android/tools/recomp/lifter/lift.py#L483-L514), ada **dua titik buta nyata** di `--exit-flags auto` yang patut langsung diperiksa:
   - `_summary_batch` ([L483-L514](file:///F:/basara_work/B4S-Android/tools/recomp/lifter/lift.py#L483-L514)) **hanya menganalisis `groups` (fungsi asli), tidak menganalisis `variants`** (`B4S_LABEL_SLEEP` dll.).
   - `entry_any` ([L155-L162](file:///F:/basara_work/B4S-Android/tools/recomp/lifter/lift.py#L155-L162)) hanya mencakup fungsi `strict` di `addr_taken` (dari `relocs kind 0`, `bindings`, dan `rip`-relative `lea`); function pointer yang dibangun lewat tabel offset/jump-table non-reloc, atau fungsi `pushf_only` (dikecualikan di L157), maupun panggilan lintas FEX/trampoline (`b4s_recomp_call`) dapat luput dari analisis liveness flag.
2. **Data race / ARM64 memory ordering yang terpicu perubahan timing:** `all7d` 13% lebih kecil (I-cache lebih baik → `JobThread` lebih cepat) ditambah variant `B4S_LABEL_SLEEP` yang mengubah ritme sinkronisasi main thread vs `JobThread`. Jika main thread sedang mendaur-ulang slot unit saat `JobThread` memanggil `g_22690` — atau ada akses memori yang luput dari urutan TSO di ARM64 (mis. lewat `memcpy` host atau pointer stack) — pergeseran timing kecil bisa membuka race yang kebetulan tertutup di `all6c`.
3. **Jalur game-state asli yang langka:** Kondisi battle tertentu menghasilkan unit `< 100` dengan kategori sentinel `0x32` sementara job masih memegangnya.

### B. Desain Eksperimen Cepat di Ponsel (Target <1 Hari untuk Jawaban Pasti)

Jangan mengandalkan menunggu crash langka secara pasif — ubah crash langka menjadi **sinyal near-miss yang langsung terukur**:

1. **Pasang Wrapper Diagnostik di `0x22690` lewat `b4s_recomp_bridge_wrap` (nol recompile modul game!):**
   - Intercept setiap panggilan ke `0x22690`. Sebelum masuk tubuh fungsi, baca `unit_id` dan tabel kategorinya.
   - Setiap kali `unit_id < 100` atau `category == 0x32` (atau mendekati kondisi sentinel/uninitialized): catat **telemetri lengkap** (`tid`, `frame_no`, `caller_rip`, dump 64 byte struct unit termasuk field state/generation, dan timestamp mutasi terakhir jika di-hook juga fungsi destroy unit).
   - Ini langsung membedakan apakah kondisi mendekati crash sering terjadi (race/rare state) atau benar-benar tidak pernah muncul di modul yang bersih.
2. **Tes "Race Amplifier" pada `all6c` (Uji penentu tercepat, ~30–60 menit!):**
   - Karena `all6c` belum pernah crash, jalankan `all6c` dengan **jitter acak mikro (`sched_yield()` atau spin 1–30 µs)** yang disuntikkan pada dispatch `JobThread` dan/atau entry wrapper `0x22690`.
   - **Jika `all6c` langsung crash atau memicu log `unit_id < 100 → 0x32` saat diberi jitter**, maka **terbukti 100% itu adalah race bawaan / memory-ordering** (bukan bug codegen `all7d`)!
3. **Matriks A/B 4-Lengan Deterministik (otomatisasi lewat `app_bench.sh` + pad-file rekaman battle):**
   - Rekam satu skenario pad-file berdurasi 3 menit di battle padat unit (banyak spawn/despawn musuh) dari save state yang sama, lalu jalankan bergantian (*interleaved* agar suhu identik) 10–15 kali per lengan:
     - **A:** `all7d` (`--exit-flags auto` + label variants)
     - **B:** `all7d-flags` (`--exit-flags all` + label variants)
     - **C:** `all7d-nolabel` (`--exit-flags auto`, tanpa label variants)
     - **D:** `all6c` (kontrol)
   - **Matriks keputusan:**
     - A & C memicu, B & D bersih → **Bug `--exit-flags auto`**. Langsung **bisect biner** daftar fungsi di `flag-model.json` (~10 iterasi build) untuk menemukan fungsi tunggal penyebabnya!
     - A & B memicu, C & D bersih → **Bug/efek timing `B4S_LABEL_SLEEP` variants**.
     - Semua lengan memicu near-miss (atau `all6c` + jitter memicu) → **Race / rare game-state** (audit barrier TSO pada struct unit & job dispatch, atau pasang guard aman pada `g_22690` bila terbukti bug game asli).
4. **Audit Statis 15 Menit di PC pada `flag-model.json`:**
   - Periksa seluruh rantai pemanggil `g_22690` (3–4 level ke atas) dan fungsi lifecycle unit, serta cek khusus fungsi yang memanggil `b4s_recomp_call`, `variants`, dan `pushf_only` di `flag-model.json`.

---

## 5. Rencana Kerja 2 Minggu ke Depan (Prioritas FPS Maksimal di Kedua Ponsel)

### Minggu 1 — Bereskan Lock/Overhead Tersembunyi & Kunci Kemenangan TBR + Recorder Dasar

| Urutan | Pekerjaan Konkret | Target Ponsel | Dampak `[Estimasi]` |
|---|---|---|---|
| **1** | **Pecahkan `submit_mutex` × `vkQueuePresentKHR` + cek `BB_BREADCRUMBS=0` + perbaiki `sched_setaffinity` EPERM** (`present_queue` terpisah jika `queueCount>=2` atau `mailbox`/lepas pacing keluar lock; ukur A/B `BB_BREADCRUMBS=0`). | **Poco X6 & 8 Elite** | `[Estimasi]` **+3–6 FPS** di X6 (hilangkan stall recorder 24,4 ms + 3k+ marker/frame); potensi lonjakan besar di 8 Elite jika kena lock yang sama! |
| **2** | **Selesaikan & ukur `BB_TBR_HOIST`** (perbaiki bug wraparound `dest >= lo`, cek `pass_uploads` untuk IB/SSBO), lalu ukur A/B `BB_TBR_MERGE`, `BB_TBR_STORE` (cek interaksi LRZ Turnip), dan `BB_TBR_BARRIER`. | **Poco X6 & 8 Elite** | `[Estimasi]` Render pass **292 → ~100/frame**; **+3–6 FPS** di X6 (hemat GMEM load/store + ~550 API call/frame) & **+15–25%** headroom CPU/GPU di 8 Elite. |
| **3** | **Ukur toggle recorder yang sudah jadi (`BB_REC_NOTIFY=1`, `B4S_FAST_COPY=1`, `BB_REC_DEDUP=1`)**, lalu lakukan **re-A/B bersih (suhu & clock terkendali)** antara `PoolSmallCopies=0` (toggle `524288`) vs `BB_DECODE_COPIES=1` (`LAG=1` & `LAG=2`) *setelah* #1 dan #2 aktif. | **Poco X6 & 8 Elite** | `[Estimasi]` **+2–4 FPS** di X6 (memutus rantai serial CPU & pangkas 16,8 ms GPU idle menjadi `<5 ms`); **+10–15%** throughput di 8 Elite. |
| **4** | **Jalankan isolasi crash `all7d` secara paralel** (wrapper `0x22690` + tes jitter `all6c` + matriks 4-lengan otomatis) & **validasi A/B `BB_WARMUP_THREADS=4`** (startup 17–25 s → `[Estimasi]` ~5–6 s). | **Keduanya** | Menutup risiko stabilitas `all7d` dalam 1–2 hari & langsung memberikan kemenangan UX boot tanpa menyita waktu jalur GPU. |
| **5** | **Ambil profil lengkap di Snapdragon 8 Elite (Qualcomm 512.800):** `BB_FRAME_STATS` (`Submit:` + `BB_TBR_STATS`) + `simpleperf` pada `bb:VkRecorder` setelah #1–#3 aktif. | **8 Elite** | Wajib sebelum Minggu 2 agar optimasi descriptor & recorder diarahkan tepat pada hotspot nyata `vulkan.adreno.so`. |

### Minggu 2 — Terobosan Descriptor & Recorder untuk Kedua Ponsel (Khususnya 8 Elite)

| Urutan | Pekerjaan Konkret | Target Ponsel | Dampak `[Estimasi]` |
|---|---|---|---|
| **6** | **Deduplikasi `pushConstants` & `pushDescriptorSetKHR`** (Fase 1, 1–2 hari), dilanjutkan **pemisahan/caching Descriptor Set untuk Texture+Sampler** (Set 0 di-cache per `TextureSet` hash / `vkUpdateDescriptorSetWithTemplate`, Set 1 khusus buffer/Dynamic UBO) agar 61% draw tidak menulis ulang descriptor tekstur/sampler. | **8 Elite (utama) & Poco X6** | `[Estimasi]` **−20–35% waktu CPU `bb:VkRecorder`** di Qualcomm 512.800 (**+8–15 FPS** jika 8 Elite recorder-bound); **+1–3 FPS** di Poco X6. |
| **7** | **Prologue Command Buffer untuk sisa pass-break** (upload >128 KiB & 4× tekstur dinamis `768×64` CPU-written) + **deduplikasi CB persisten** jika memakai `BB_DECODE_COPIES=1`. | **Poco X6 & 8 Elite** | `[Estimasi]` Hilangkan sisa break image-barrier/large-buffer; pangkas memcpy decode dari ~11–14 MB ke **~3–5 MB/frame**. |
| **8** | **De-virtualisasi `RecordChunk`** (flat tagged-opcode POD stream) **hanya jika** profil pasca-#6 menunjukkan `libmain` masih >20% dari `bb:VkRecorder`, plus **preset mobile & frame pacing** (`--no-water-reflection`, `--motion-blur simple`, `B4S_FPS30` di X6) + integrasi helper `Prepare` berbasis recipe-subset (bukan 64k shader). | **Keduanya** | `[Estimasi]` Target realistis akhir Minggu 2: **Poco X6 stabil ~27–33 FPS** (lock mulus 30 FPS dengan preset mobile) & **8 Elite stabil 45–60 FPS** di battle Osaka 540p. |

### Apa yang Harus Di-Drop / Ditunda (Selama 2 Minggu Ini)

1. **DROP `BB_EARLY_LABEL` secara permanen:** Secara matematis sudah terbukti tidak memiliki slack slot (`ndraw-native-feasibility.md` §12.9). Jangan habiskan waktu lagi mencari aturan slot ajaib; ganti dengan `submit_mutex` fix + `PoolSmallCopies=0` / `BB_DECODE_COPIES=1` yang dirampingkan.
2. **TUNDA (freeze 2 minggu) `nDraw native` LCUE synthesis & native replay (M1/M2):** M1 masih memanggil `Rasterizer::Draw` (nol tambahan FPS sampai M2/M3 selesai — pekerjaan berminggu-minggu), sementara `BB_TBR_HOIST` + fix `submit_mutex` + optimasi descriptor di jalur PM4 memberi kemenangan FPS jauh lebih besar dan langsung terasa dalam hitungan hari. Evaluasi ulang `nDraw native` di akhir Minggu 2 hanya jika overhead decode PM4 (`GpuComm`) kembali menjadi bottleneck utama.
3. **DROP Secondary Command Buffers & `BB_VK_RECORD_THREADS > 1`:** Kompleksitas dan risiko bug/contention di driver Qualcomm proprietary terlalu tinggi; reduksi jumlah API call & descriptor write di 1 thread jauh lebih aman dan efektif.
4. **DROP kompilasi/translasi offline seluruh 64.899 shader GCN:** Di gameplay yang sudah memiliki cache, compile shader/pipeline sudah **0/frame**; `BB_WARMUP_THREADS=4` pada ~970 pipeline recipe sudah memangkas waktu start 17–25 s menjadi ~5–6 s. Cukup jalankan translasi `Prepare` khusus subset recipe saja nanti sebagai QoL latar belakang.
5. **DROP tuning `BB_EARLY_SUBMIT` & mikro-optimasi lifter lebih lanjut (di luar root-cause crash `all7d`):** GPU idle 16,8 ms disebabkan serialisasi CPU/lock (bukan timing submit), dan main thread game hanya memakai ~31–34% CPU di battle — keduanya bukan bottleneck FPS saat ini.

---

## Referensi & Sumber

- **Kode & Log Internal B4S-Android:**
  - [vk_presenter.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp#L1154-L1173), [vk_instance.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp#L314), [L463-L468](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp#L463-L468), [L762-L763](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp#L762-L763), [vk_swapchain.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp#L364-L408), [L534-L550](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp#L534-L550)
  - [vk_breadcrumbs.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_breadcrumbs.cpp#L59-L95), [L252-L258](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_breadcrumbs.cpp#L252-L258), [vk_scheduler.h](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.h#L686-L695), [L896-L908](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.h#L896-L908), [vk_scheduler.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L129-L132), [L430](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L430), [L724](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L724), [L1422-L1453](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp#L1422-L1453)
  - [buffer_cache.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp#L1081), [L1153-L1196](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp#L1153-L1196), [vk_rasterizer.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp#L2663-L2859), [L3409](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp#L3409)
  - [vk_pipeline_common.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_common.cpp#L26-L137), [vk_graphics_pipeline.cpp](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp#L45-L49), [L465](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp#L465), [L502-L556](file:///F:/basara_work/B4S-Android/runtime/gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp#L502-L556)
  - [lift.py](file:///F:/basara_work/B4S-Android/tools/recomp/lifter/lift.py#L104-L185), [L483-L514](file:///F:/basara_work/B4S-Android/tools/recomp/lifter/lift.py#L483-L514)
  - [ndraw-native-feasibility.md](file:///F:/basara_work/B4S-Android/docs/research/ndraw-native-feasibility.md) (§12.9), [early_label_sim.py](file:///F:/basara_work/B4S-Android/tools/ndraw/test/early_label_sim.py), [ndraw-native-design.md](file:///F:/basara_work/B4S-Android/docs/research/ndraw-native-design.md) (§1), [adreno-tbr-audit.md](file:///F:/basara_work/B4S-Android/docs/research/adreno-tbr-audit.md), [optimize-roadmap-agy.md](file:///F:/basara_work/B4S-Android/docs/research/optimize-roadmap-agy.md)
  - [20261202-man2/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man2/game.log#L26329-L26339), [20261202-man1/game.log](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-man1/game.log#L60495-L60498), [20261202-earlylabel2-ab.txt](file:///F:/basara_work/B4S-Android/build/phone-logs/20261202-earlylabel2-ab.txt)
- **Standar & Dokumentasi Eksternal:**
  - Khronos Vulkan Specification — *Host Write Ordering Guarantees* (§7.9) & `vkCmdUpdateBuffer` (`VUID-vkCmdUpdateBuffer-renderpass`): https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html
  - Khronos Vulkan-Samples — *Mobile/TBDR Best Practices* (Render Passes, Descriptor & UBO/Dynamic Buffer usage): https://github.com/KhronosGroup/Vulkan-Samples
  - Qualcomm Adreno GPU Best Practices (GMEM/Render Pass continuity, UBO constant path vs SSBO, descriptor overhead): https://docs.qualcomm.com
  - Mesa Freedreno/Turnip — `VK_AMD_buffer_marker` & `VK_KHR_dynamic_rendering` / LRZ behavior: https://docs.mesa3d.org/drivers/freedreno.html
