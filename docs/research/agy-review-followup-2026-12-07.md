# Tindak Lanjut Review Optimasi & Diagnostik B4S-Android (2026-12-07)

Dokumen ini berisi hasil analisis kode, desain arsitektur, penilaian risiko, patch usulan (belum diterapkan, disimpan terpisah di `build/agy/`), dan rencana uji di HP untuk lima topik tindak lanjut pada branch `static-recomp` (`F:\basara_work\B4S-Android`). Seluruh rujukan `file:baris` diverifikasi langsung dari source per 2026-12-07; tidak ada file sumber yang dimodifikasi.

Daftar patch usulan terkait:
- `build/agy/01-dense-arena-deferred-free.patch` — deferred free untuk dense arena yang diganti (`BufferCache::GetDenseArena` + `ReapRetiredDenseArenas`).
- `build/agy/02-srt-vm-fastpath.patch` — jalur cepat `SrtPureOp` 8-byte + loop AOT ARM64 `b4s_srt_run_pure` (tanpa JIT) + verifikasi bit-exact.

---

## Ringkasan Eksekutif

| # | Topik | Temuan Utama | Patch / Aksi |
|---|---|---|---|
| 1 | Deferred free dense arena | `GetDenseArena` tidak pernah membebaskan `UniqueBuffer` lama; menyimpan cangkang `Buffer` di `std::deque<Buffer> arenas` lalu memanggil `old->buffer.Destroy()` setelah `scheduler.IsFree(CurrentTick() + 1)` mencegah pointer ABA sekaligus mengembalikan ratusan MiB VRAM di Mali | `build/agy/01-dense-arena-deferred-free.patch` (`B4S_FREE_REPLACED_ARENAS=1`) |
| 2 | SRT interpreter fast-path | `RunSrtProgram` mengalokasikan `Vm` 2.112 B, memakai op 32 B, memanggil `extern "C"` per op, dan `&vm` escape ke `Step()`. 99%+ walker adalah pohon immediate murni -> kompilasi ke `SrtPureOp` 8 B + loop AOT ARM64 `b4s_srt_run_pure` (nol `bl`, salinan 64-bit aligned, nol stack traffic di depth 1) | `build/agy/02-srt-vm-fastpath.patch` (`B4S_SRT_FAST=1`, `B4S_SRT_VERIFY=1`) |
| 3 | `BB_GUEST_IN_PLACE=1` + `BB_PC_MODEL_ANY_GPU=1` | 4 risiko keras di Android: (a) `SystemMemoryType` tidak mensyaratkan `HOST_COHERENT`, (b) `WriteTracking()` mati otomatis padahal `BbGuestHooks` adalah stub di ARM64 dan bukan alamat Basara 4, (c) Mali/`dense_arenas` tidak mematikan `GuestInPlace()` sehingga write tracking mati total, (d) dma-buf mem-pin 2–3 GiB RAM tak bisa di-swap/zRAM (picu `lmkd`) + potensi gagal `mmap` offset non-nol (`whole_only`) | Jangan aktifkan default; jalankan protokol A/B bertahap dengan `BB_WRITE_TRACKING=1` dulu |
| 4 | Isolasi flag TBR (`HOIST/MERGE/DEPTHRW/DISCARD`) | Kombinasi 4 flag turun ke 16,3 fps & flicker rumput/bayangan di prep screen. Isolasi 1 flag per run dengan `B4S_FPS_LIMIT=60`, kontrol `TU_DEBUG=sysmem`, diagnostik `BB_TU_TRACE=1`, dan deteksi flicker otomatis berbasis burst frame + ROI luminance/diff | Matriks A/B 12 lengan + skrip metrik flicker screenshot |
| 5 | Mali-G52 hang & Mali-G615 layar hitam | **G52 hang:** tersangka utama `B4S_LOW_LATENCY=1` (memaksa `MAILBOX`/`FIFO_RELAXED` + `minImageCount` tanpa ekstra buffer + hold flip `GpuComm`) dan/atau `PANVK_WSI_SW_CACHED=1`; `B4S_PRESENT=legacy` kemungkinan tidak perlu dan justru memangkas fps ke 4–12. **G615 hitam:** `PANVK_WSI_SW_CACHED=1` adalah flag khusus fork faux123 (diabaikan Mesa 26.3.1); selain alpha 0 (`post_process.frag`), tersangka kuat adalah AFBC/gralloc mismatch, sync-fd semaphore `present_ready`, `vkCmdBlitImage` CSF, dan format BGRA/RGBA | Matriks isolasi 3 run di G52 + golden test dump internal vs `screencap` & 6 tes pembeda di G615 |

---

## Tugas 1 — Deferred Free untuk Dense Arena (`buffer_cache.cpp`)

### 1.1 Temuan Kode (`file:baris`)

1. **Alokasi dan penggantian dense arena tanpa pembebasan:**
   - `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp:585-594`: Saat `!instance.IsSparseBufferSupported() || sparse_refused`, `dense_arenas = true` dengan `arena_page_bits = 26` (64 MiB default, dapat diubah via `B4S_ARENA_MB`).
   - `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp:1526-1582` (`GetDenseArena`): Ketika rentang blok melintasi halaman yang sudah memiliki satu atau lebih arena, fungsi membuat `new_arena` di `arenas.emplace_back(...)` (`:1551`), menyalin seluruh isi arena lama via `runtime.CopyBuffer(other, new_arena, ...)` (`:1557`), memperbarui `address_space[page] = new_arena` (`:1562`), memperbarui BDA page table jika `bda_table` aktif (`:1572`), dan memanggil `scheduler.GetDynamicState().InvalidateBindCache()` (`:1580`).
   - Seluruh arena di `old` tidak pernah dihancurkan — komentar di `:1524-1525` eksplisit mencatat *"they stay alive (recorded commands may still name them), so their memory is not given back"*.
   - Akibatnya di Mali-G57 (`docs/research/memory-adaptive.md`), total dense arena saat battle membengkak hingga **~700 MiB** (dibanding 128 MiB residency di Poco X6 dengan sparse). Menurunkan `B4S_ARENA_MB` ke 16–32 MiB tanpa deferred free justru **memperburuk** kebocoran karena batas halaman lebih sering terlewati -> merge lebih banyak (mis. 16 + 16 -> 32, lalu + 16 -> 48, + 16 -> 64 membocorkan 112 MiB hanya untuk 1 arena 64 MiB).

2. **Kepemilikan memori & mekanisme destruksi yang sudah ada:**
   - `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.h:451`: `std::deque<Buffer> arenas;` menjamin stabilitas pointer (`const Buffer*`) selama tidak ada penghapusan elemen di tengah deque.
   - `runtime/gpu/shadps4/video_core/buffer_cache/buffer.h:203`: `UniqueBuffer buffer;` adalah member publik pada `struct Buffer`.
   - `runtime/gpu/shadps4/video_core/buffer_cache/buffer.cpp:97-110` (`UniqueBuffer::Destroy()`): idempoten — mengurangi `MemStats::buffer_bytes[accounted_type]`, memanggil `vmaDestroyBuffer(allocator, buffer, allocation)`, dan mengosongkan `buffer`, `allocation`, `bda_addr`. Aman dipanggil lebih awal dan kembali dipanggil oleh `~UniqueBuffer()` saat shutdown.
   - `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp:3280-3286` & `:3350`: `b4s_gpu_memory_split` dan `b4s_gpu_mem_read` (dibaca governor `B4S_MEM_ADAPT`) melapor langsung dari `MemStats::dense_arena_bytes` dan `MemStats::replaced_arena_bytes`.

3. **Semantik tick & timeline semaphore di `Scheduler`:**
   - `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_semaphore.h:23-37`: `current_tick` mulai dari 1. Selama perekaman submission `T`, `scheduler.CurrentTick()` mengembalikan `T`. Saat submission keluar (`vk_scheduler.cpp:1436, 1537`), `work_semaphore.NextTick()` mengambil `T` sebagai `signal_value` dan menaikkan `current_tick` menjadi `T + 1`.
   - `vk_semaphore.h:31-33`: `IsFree(tick)` hanya membaca cache `KnownGpuTick() >= tick` tanpa ioctl. Driver hanya ditanya saat `work_semaphore.Refresh()` dipanggil (`vk_scheduler.cpp:1367, 1527-1528`).
   - `buffer_cache.cpp:1948`: Pola serupa di `ProcessIdleBlocks()` menunggu `scheduler.GetWorkSemaphore()->IsFree(chunk.empty_tick + 1)`.

### 1.2 Analisis Race & Lifetime Lengkap

Agar pemanggilan `old->buffer.Destroy()` (`vmaDestroyBuffer`) 100% bebas *use-after-free*, *GPU page fault*, dan *handle ABA*, setiap pemegang referensi ke `const Buffer*`, `vk::Buffer`, dan `VkDeviceAddress` diaudit sebagai berikut:

| Pemegang Referensi | Lokasi Kode | Masa Hidup & Interaksi dengan Merge | Mengapa Aman dengan `retire_tick = CurrentTick() + 1` + Shell Retention |
|---|---|---|---|
| `BufferCache::address_space` | `buffer_cache.cpp:1561-1563` | Langsung diarahkan ke `new_arena` di dalam `GetDenseArena` | Tidak ada lookup baru yang pernah menerima `old_arena` setelah `GetDenseArena` kembali |
| `BufferCache::arenas` | `buffer_cache.h:451` | `std::deque<Buffer>` | **Jangan `erase()` dari `arenas`**. Hanya panggil `old->buffer.Destroy()`. Cangkang `Buffer` (~100 B × <50 merge ≈ 5 KiB) tetap di `deque` -> alamat `const Buffer*` tidak pernah dibebaskan/dipakai ulang (nol masalah ABA!) dan pointer arena lain tidak pernah invalid |
| `Runtime::CopyBuffer` (copy isi lama ke baru) | `buffer_cache.cpp:1557` | Direkam ke tick `T = CurrentTick()` | GPU selesai mengeksekusi copy sebelum `work_semaphore >= T` |
| `Rasterizer::buffer_infos` & `bound_buffers` (merge di tengah 1 draw) | `vk_rasterizer.cpp:3574`, `vk_rasterizer.h:565-573` | Buffer slot 0 bisa sudah mengambil `old_arena->Handle()`, lalu buffer slot 1 / VB / IB memicu `GetDenseArena` pada draw yang sama | Draw direkam ke tick `T` (atau paling buruk `T + 1` jika helper internal memicu `Flush()` di tengah draw). Menunggu `retire_tick = T + 1` menjamin seluruh draw yang sempat mengoleksi `old_arena->Handle()` sudah selesai dieksekusi GPU! |
| `Rasterizer::vertex_binds.bind_cache_buffers` & `index_bind.cache_handle` | `vk_rasterizer.h:693-715`, `buffer_cache.cpp:1580` | **Edge case halus:** Jika `ResolveVertexBuffers` menyimpan `old_arena->Handle()`, lalu `ResolveIndexBuffer` memicu merge (menaikkan `epoch`), `EmitVertexBuffers` tetap mem-bind `old_arena->Handle()` dan mencatatnya di `bind_cache_buffers` dengan `epoch` baru. Jika `VkBuffer` langsung dihancurkan lalu handle numeriknya dipakai ulang driver dalam command buffer yang sama, penghapusan duplikat bisa salah skip | Tidak mungkin terjadi dalam command buffer yang sama: `IsFree(T + 1)` baru bisa `true` setelah minimal 2 `SubmitExecution`/`SubmitAsync`, yang selalu memanggil `AllocateWorkerCommandBuffers()` -> `dynamic_state.Invalidate()` (`vk_scheduler.cpp:1415`) sehingga `epoch` pasti sudah berubah dan bind cache otomatis invalid! |
| `Runtime::barrier_tracker` & `access_memo` | `vk_runtime.cpp:822-890, 972-973` | Menyimpan `reinterpret_cast<u64>(const Buffer*)` sebagai key (tidak pernah dereferensi pointer) | `FlushBarriers()` membersihkan tree dan menaikkan `access_epoch`. Bahkan jika ada entri sisa, alamat `const Buffer*` tidak pernah dipakai ulang karena cangkang tetap di `arenas` |
| `BufferCache::sync_memos` | `buffer_cache.cpp:2782-2804` | Key `(const Buffer* arena, addr, size, tick, epoch)` | Alamat `old_arena` tidak pernah dipakai ulang, dan `tick` sudah berganti saat `IsFree(T + 1)` tercapai |
| `BB_ASYNC_SUBMIT=1` (recording worker thread) | `vk_scheduler.cpp:1536-1636` | Lambda `Record([src=old->Handle(), ...])` mungkin belum dijalankan worker saat `GetDenseArena` kembali | Di `SubmitAsync`, tugas `vkQueueSubmit` adalah *ordered task* yang berjalan **setelah** semua chunk tick `T` selesai direkam, dan `work_semaphore` baru diberi sinyal `T` **setelah** GPU selesai mengeksekusi submission `T`. Jadi `IsFree(T + 1)` secara matematis menjamin seluruh recorder worker sudah selesai menggunakan `old->Handle()` |
| `BB_DRAW_PIPE=1` (Stage A / Stage B) | `vk_rasterizer.cpp:1112-1250` | Stage A hanya memakai `constant_ring`; hanya Stage B (atau GpuComm saat pipe mati) yang memanggil `GetDenseArena`, `Maintain`, dan `SubmitPendingArenaBinds` | Seluruh operasi baca/tulis `retired_dense_arenas` dan `old->buffer.Destroy()` terjadi di **satu thread yang sama** (producer thread `Scheduler`). Tidak perlu mutex tambahan |
| `FastReadback` (`ReadMemory` / `DownloadMemory`) | `buffer_cache.cpp:807-960` | Berjalan di thread GPU (`SendCommand<true>` atau `assume_locks` setelah `DrainDrawPipe`), menunggu fence sinkron sebelum return | Tidak pernah menyimpan `const Buffer*` melampaui akhir fungsi `DownloadMemory`, dan terurut dengan `ReapRetiredDenseArenas()` di thread yang sama |
| `bda_pagetable_buffer` (`BB_DIRECT_MEMORY_ACCESS=1`) | `buffer_cache.cpp:1564-1572, 1584-1610` | `WriteBdaEntries` merekam `CopyBuffer` ke `bda_pagetable_buffer` pada tick `T` (disertai barrier otomatis di `BindBuffers`). Shader sebelum `T` membaca BDA lama (masih hidup hingga `T + 1`), shader sesudah `T` membaca BDA baru | Aman; tidak ada shader PS4 yang menyimpan `VkDeviceAddress` host lintas frame di guest memory |
| `desc_cache` (slot layout M2) | `vk_rasterizer.h:583-598` | Set 0 hanya menyimpan image + sampler; buffer memakai push descriptors (set 1) per draw | Tidak ada referensi `VkBuffer` yang disimpan lintas draw di `desc_cache` |
| Loop `for (const auto& arena : arenas)` | `buffer_cache.cpp:1868, 2154, 2577, 2630, 2710` | Hanya dijalankan untuk sparse binds (`!dense_arenas`) | Tidak pernah dijalankan pada mode `dense_arenas` |

### 1.3 Desain & Rekomendasi

Patch usulan tersedia di `build/agy/01-dense-arena-deferred-free.patch`:
1. Tambah `std::deque<RetiredDenseArena> retired_dense_arenas;` (urutan FIFO karena `retire_tick` monoton naik) dan `void ReapRetiredDenseArenas();` di `BufferCache`.
2. Di `GetDenseArena`:
   - Panggil `ReapRetiredDenseArenas()` **sebelum** `arenas.emplace_back(...)` agar blok VMA lama bisa langsung dipakai ulang saat burst merge di stage load.
   - Setelah `InvalidateBindCache()`, jika `!old.empty() && FreeReplacedArenas()` (`B4S_FREE_REPLACED_ARENAS`, default `1`, `=0` untuk kontrol A/B), antrekan tiap `other` dengan `retire_tick = scheduler.CurrentTick() + 1`.
3. Di `ReapRetiredDenseArenas()`:
   - Fast-exit jika antrean kosong (nol overhead di steady-state, nol ioctl).
   - Jika `!scheduler.IsFree(front.retire_tick)`, panggil `scheduler.GetWorkSemaphore()->Refresh()` sekali.
   - Pop semua entri dengan `scheduler.IsFree(retire_tick)`, panggil `old->buffer.Destroy()`, kosongkan `old->mapped_data`, kurangi `MemStats::dense_arena_bytes`, `dense_arenas`, `replaced_arena_bytes`, `replaced_arenas`, dan tambah `freed_replaced_arena_bytes` / `freed_replaced_arenas`.
4. Panggil `ReapRetiredDenseArenas()` di 3 titik pada producer thread: `GetDenseArena`, `Maintain()`, dan `SubmitPendingArenaBinds()` (dipanggil di setiap `Flush`/`Submit`).
5. **Rekomendasi lanjutan setelah patch terbukti stabil:** Turunkan default `B4S_ARENA_MB` pada `dense_arenas` dari `64` ke **`16` atau `32`** (di `buffer_cache.cpp:587`) khusus perangkat no-sparse/Mali — karena merge kini tidak lagi bocor, arena halaman 16–32 MiB akan memangkas pemborosan ruang kosong di sekitar ~35 MiB data aktif battle secara drastis.

### 1.4 Risiko

- **Fragmentasi VMA sementara saat lonjakan merge berturut-turut dalam 1 submission:** Jika 3 merge terjadi dalam submission `T` yang sama, puncak sementara tetap menahan arena lama + baru selama 1–2 submission (~33–100 ms) hingga GPU selesai, lalu turun kembali. Mitigasi: pemanggilan `ReapRetiredDenseArenas()` di `GetDenseArena` sebelum alokasi baru meminimalkan puncak lintas submission.
- **Overhead copy saat `B4S_ARENA_MB` terlalu kecil (mis. 4–8 MiB):** Halaman terlalu kecil memicu banyak `vkCmdCopyBuffer` pada menit awal load stage. Nilai manis adalah **16 MiB atau 32 MiB** (uji keduanya di Mali-G57).

### 1.5 Langkah Uji di HP

1. **Verifikasi fungsional di Poco X6 (simulasi no-sparse):**
   - Jalankan `battle_bench.sh` dengan `B4S_NO_SPARSE=1 B4S_ARENA_MB=16 B4S_FREE_REPLACED_ARENAS=1 BB_FRAME_STATS=1` dan bandingkan dengan `B4S_FREE_REPLACED_ARENAS=0`.
   - Periksa baris `Memory split` di `game.log`: pastikan `pending free` turun ke `0 MiB in 0` beberapa detik setelah masuk battle, `freed` > 0 MiB, dan `dense arenas` jauh lebih rendah daripada kontrol `=0`.
   - Pastikan **0 `VK_ERROR_DEVICE_LOST`**, **0 artefak geometri/partikel** saat perpindahan menu -> prep -> battle -> balik menu -> battle lagi (uji minimal 2× masuk-keluar battle untuk menguji merge berulang).
2. **Uji di Mali-G57 MC2 (Helio G99, PanVK faux123):**
   - A/B: `B4S_ARENA_MB=64 B4S_FREE_REPLACED_ARENAS=0` vs `B4S_ARENA_MB=32 B4S_FREE_REPLACED_ARENAS=1` vs `B4S_ARENA_MB=16 B4S_FREE_REPLACED_ARENAS=1`.
   - Target lulus: `dense arenas` di battle turun dari ~700 MiB menjadi <250 MiB, `allocation failures` tetap 0, tidak ada regresi fps setelah stage selesai load.

---

## Tugas 2 — Fast-Path SRT Interpreter Tanpa JIT (`srt_vm.cpp`)

### 2.1 Temuan Kode & Profil Pola Program SRT (`file:baris`)

1. **Di mana biaya ~1,8 µs/draw muncul:**
   - `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp:646-683` (`TryPreparedPipeline`): Untuk setiap draw (yang `trust_flat == false`, yaitu seluruh jalur PM4 standar), loop stage (VS + PS = **2×/draw**, ~3.200 panggilan/frame di battle) memanggil `info.RefreshFlatBuf()` (`:677`) lalu `std::memcmp` terhadap `stage.flat` (`:679`).
   - `runtime/gpu/shadps4/shader_recompiler/info.h:293-305` (`RefreshFlatBuf`): menyalin 16 dword `user_data`, lalu memanggil `srt_info.walker_func(...)` -> `RunSrtProgram` (`runtime/gpu/compat/srt_walker_ref.h:31-36`).
   - Walker yang sama juga dijalankan oleh thread `DrawPreparation` (`vk_pipeline_cache.cpp:1445`), sehingga total 4× per draw di proses!

2. **Pola program yang paling sering dihasilkan oleh `FlattenExtendedUserdataPass`:**
   - `runtime/gpu/shadps4/shader_recompiler/ir/passes/flatten_extended_userdata_pass.cpp:603-709` (`PushPtr`, `VisitPointer`, `GenerateSrtProgram`):
     - **Akar (`srt_roots`):** umumnya 1 akar SGPR (kadang 2–3).
     - **Masuk tabel (`PushPtr`, `:603-616`):** pada shader MT Framework / Gnmx LCUE (Basara 4), hampir seluruh offset SRT adalah konstanta waktu kompilasi (`off_dw.IsImmediate()`):
       `push rdi` -> `mov rdi, [rdi + off_dw*4]` -> `mov r10, 0xFFFFFFFFFFFF` -> `and rdi, r10`.
     - **Salinan descriptor (`VisitPointer`, `:643-664`):** Karena `PtrUserList` diurutkan berdasarkan offset immediate menaik (`:156-184`), descriptor yang bersebelahan di guest SRT (V# 4 dword, T# 8 dword, S# 4 dword, pointer 2 dword) selalu menjadi **run dword kontinu** (`CopyRun` dengan `count` tipikal 2, 4, 8, 12, 16).
     - **Kedalaman pohon:** mayoritas depth 1 (root -> tabel tunggal -> copy -> `pop rdi` -> `ret`) atau depth 2 (root -> sub-tabel -> copy -> `pop` -> `pop` -> `ret`). Offset terkomputasi (`ComputeOffset`, `:545-601`) jarang dan hanya muncul di sedikit shader dengan indexing dinamis.

3. **Mengapa `RunSrtProgram` saat ini (`runtime/gpu/compat/srt_vm.cpp:329-370`) masih mahal (~900 ns/stage):**
   - **Frame stack raksasa `sizeof(Vm) == 2.112 byte`** (`srt_vm.cpp:40-45, 330`): `uint64_t stack[256]` + `regs[6]` di stack setiap panggilan.
   - **Pointer `&vm` escape ke `Step(vm, *op->insn)`** (`srt_vm.cpp:364`): Karena `case FastOp::Slow:` berada di fungsi yang sama dengan `extern "C"` calls (`b4s_srt_load64`, `b4s_srt_load32`, `b4s_srt_copy32`), Clang tidak bisa membuktikan bahwa panggilan eksternal tidak meng-alias `vm` — memaksa `vm.regs[]` dan `vm.sp` di-spill/reload dari memori di setiap iterasi loop!
   - **Ukuran `SrtFastOp` 32 byte per op** (`srt_vm.cpp:238-246`): Setengah cache line per instruksi (15–30 op = 8–15 cache line per shader × ~1.000 shader -> thrashing L1D cache).
   - **Overhead `bl` eksternal per op + loop copy 1 dword per iterasi:** Di `runtime/gpu/compat/srt_vm_loads.S:8-41`, setiap `Enter`, `Copy`, dan `CopyRun` melakukan panggilan fungsi penuh (`bl` + `ret`) lintas TU, dan `b4s_srt_copy32` menyalin 4 byte per iterasi (5 instruksi/dword) meskipun sumber 8-byte aligned dan `count` = 4 atau 8 dword.
   - **`Push`/`Pop` yang mubazir pada depth 1:** Root `Enter` mendorong `user_data` ke `vm.stack[]` lalu `Pop` di akhir mengambilnya kembali tepat sebelum `Ret` (atau sebelum root berikutnya yang sebenarnya hanya butuh `user_data`).

### 2.2 Desain Fast-Path Tanpa JIT

Patch usulan di `build/agy/02-srt-vm-fastpath.patch` mengompilasi semua walker pohon immediate murni (tanpa `Slow`/`Push`, mask `0xFFFFFFFFFFFF`, offset dword masuk `uint16_t`, kedalaman <= 16) menjadi aliran **`SrtPureOp` berukuran tepat 8 byte** (kompresi 4× — mayoritas walker muat dalam 1 cache line 64 B!):

```text
SrtPureOp (8 byte, dipetakan ke 1 register 64-bit x7 lewat `ldr x7, [x0], #8`):
  [7:0]   op     : 0=CopyRun (terpanas -> `cbz`), 1=Ret, 2=EnterRoot, 3=Enter, 4=Pop
  [15:8]  pad    : 0
  [31:16] count  : jumlah dword (>= 1)
  [47:32] src_dw : offset dword sumber (dari user_data untuk EnterRoot, atau cur)
  [63:48] dst_dw : offset dword tujuan pada flat_dst
```

Optimasi kunci (100% AOT, tanpa JIT / tanpa W^X):
1. **Elisi `Push`/`Pop` untuk depth 1:** `Enter` pada depth 0 dikompilasi menjadi `EnterRoot` (membaca langsung dari `user_data + src_dw*4`, tanpa push). `Pop` saat depth 1 -> 0 dan `Pop` tepat sebelum `Ret` dihapus seluruhnya. Untuk walker depth 1, **0 byte stack disentuh**.
2. **Eksekutor tunggal AOT ARM64 `b4s_srt_run_pure` (`srt_vm_loads.S`, ~45 instruksi / ~180 B):**
   - Hanya memakai register *caller-saved* (`x0–x11`): nol spill callee-saved, nol frame pointer, nol `Vm` 2 KiB, nol `bl` per op!
   - Mask `0x0000FFFFFFFFFFFF` dimuat sekali di prolog dengan 1 instruksi (`movn x6, #0xFFFF, lsl #48`).
   - **Salinan 64-bit berpasangan (2 dword/iterasi)** untuk `count >= 2` saat alamat sumber 8-byte aligned (`tst x10, #7`).
   - **Bukti keamanan fault-tolerance untuk `ldr x3, [x10]` 64-bit:** Karena `(x10 & 7) == 0` dan ukuran halaman OS >= 4.096 byte (kelipatan 8), `[x10, x10 + 8)` dijamin 100% berada dalam **satu halaman OS yang sama**. Jika halaman terpetakan, kedua dword terbaca identik (little-endian). Jika halaman tidak terpetakan, `ldr x3, [x10]` fault -> `SrtWalkerFaultHandler` mengenolkan penuh 64-bit `regs[3] = 0` dan melompat `pc += 4` -> menulis `0, 0`, identik bit-demi-bit dengan dua `ldr w3` yang keduanya fault pada halaman yang sama! Sumber yang tidak 8-byte aligned atau sisa ganjil otomatis memakai loop 32-bit `b4s_srt_pure_copy32_insn`.
3. **Nol `thread_local` dan nol static guard di `RunSrtProgram`:** Mode `B4S_SRT_FAST` (`0`=interpreter, `1`=pure+fallback, `2`/`legacy`=SrtFastOp lama) dan `B4S_SRT_VERIFY` dibaca sekali di `CompileSrtWalker` (waktu kompilasi shader) dan disimpan sebagai field bool biasa di `SrtProgram`.
4. **Catatan arsitektur lanjutan (di luar patch, karena `vk_pipeline_cache.cpp` dipegang agent lain):** Setelah `RunSrtProgram` cepat, `TryPreparedPipeline` (`vk_pipeline_cache.cpp:677-680`) masih melakukan `RefreshFlatBuf()` lalu `memcmp(flattened_ud_buf, stage.flat)`. Menambah varian `CompareAndCopySrtProgram` atau memverifikasi `user_data` + pointer root saat `trust_flat` memungkinkan bisa menghemat `memcmp` terpisah tersebut di tahap berikutnya.

### 2.3 Cara Verifikasi Bit-Exact

1. **Differential host benchmark (`tools/bench/srt_vm_test.sh`):**
   - Patch menambahkan kasus uji terarah di `tools/bench/srt_vm_test.cpp`: tabel kosong (`Enter` + `Pop`), alamat sumber tak-selaras `+4`, dan `CopyRun` yang **melintasi batas valid/unmapped** (bagian awal terbaca, bagian akhir fault -> 0) baik pada offset genap maupun ganjil.
   - Jalankan di host Linux untuk kedua mode:
     - `WS=... bash tools/bench/srt_vm_test.sh 5000 200 0` (100% pure walkers)
     - `WS=... bash tools/bench/srt_vm_test.sh 5000 200 1` (campuran pure + computed offsets)
   - Kriteria: `results identical` dan `directed edge cases ... identical`.
2. **Differential test langsung di HP ARM64 (menguji `b4s_srt_run_pure` assembly + signal handler nyata):**
   - Jalankan game di Poco X6 dengan `B4S_SRT_VERIFY=1` (menu -> prep -> battle 30 detik). Setiap panggilan `b4s_srt_run_pure` dibandingkan bit-exact dengan `RunSrtWalker` (interpreter acuan) pada rentang `[16, max_dst_dw)` dan langsung `abort()` jika ada selisih 1 bit pun.
3. **Benchmark A/B di HP (`BB_SECTIONS=1` & `simpleperf`):**
   - Bandingkan `B4S_SRT_FAST=1` (pure ARM64) vs `B4S_SRT_FAST=legacy` (`SrtFastOp` lama) vs `B4S_SRT_FAST=0` (interpreter) di Poco X6 Osaka battle (`COOL=40`, ABBA, `B4S_PRESET=kualitas`, `BB_SECTIONS=1`).
   - Target: pangkas biaya `TryPreparedPipeline` / SRT walker dari ~1,8 µs/draw menjadi ~0,4–0,7 µs/draw (−1,0 sampai −1,4 µs/draw di GpuComm + beban lebih rendah di thread `DrawPreparation`).

### 2.4 Risiko

- **Layout struct `SrtPureOp` vs assembly `srt_vm_loads.S`:** Perubahan field `SrtPureOp` harus sinkron dengan bit-shift di `srt_vm_loads.S` (`static_assert(sizeof(SrtPureOp) == 8)` sudah menjaga ukuran; `B4S_SRT_VERIFY=1` segera menangkap mismatch layout).
- **Signal handler PC check:** Di `SrtWalkerFaultHandler`, 3 label baru (`b4s_srt_pure_load64_insn`, `b4s_srt_pure_copy64_insn`, `b4s_srt_pure_copy32_insn`) harus tetap cocok dengan register tujuan (`x4` untuk load64, `x3`/`w3` untuk copy64/copy32).

---

## Tugas 3 — Risiko `BB_GUEST_IN_PLACE=1 BB_PC_MODEL_ANY_GPU=1` di Turnip/Adreno & Mali

### 3.1 Temuan Kode (`file:baris`)

1. **Syarat pemilihan tipe memori dma-buf (`runtime/gpu/shim/bbport_guest_memory.cpp:39-47`):**
   - `SystemMemoryType` hanya meminta `eHostVisible | eHostCached` (dan mengizinkan `eDeviceLocal` bila `unified_memory = instance.IsIntegrated()`). **Tidak mensyaratkan `VK_MEMORY_PROPERTY_HOST_COHERENT_BIT`.**
   - `runtime/gpu/shadps4/video_core/buffer_cache/buffer.cpp:247`: Konstruktor `Buffer(..., vk::DeviceMemory memory, ...)` memaksa `is_coherent = true` tanpa memeriksa `propertyFlags`!
2. **Gate GPU & probe dma-buf (`bbport_guest_memory.cpp:143-238`):**
   - `PcModelGpu` (`:143-157`) hanya mengaktifkan otomatis di AMD (`0x1002`) kecuali `BB_PC_MODEL_ANY_GPU=1`.
   - `Usable` (`:159-238`) menguji `VK_KHR_external_memory_fd` + `VK_EXT_external_memory_dma_buf`, lalu menguji `mmap` pada offset 0 dan offset 1 MiB. Jika offset 1 MiB gagal, ia beralih ke `whole_only = true` (`runtime_memory_set_guest_chunk_whole(1)`).
3. **Alokasi dma-buf di runtime (`runtime/pcport/runtime_memory.c:114-146, 433-521`):**
   - Mode grid memakai `CHUNK = 256 MiB` (`:114`), sedangkan `whole_chunks` (`:135-146`) mengalokasikan satu `vkAllocateMemory` sebesar **seluruh** panggilan `direct_allocate` game.
   - `zero_phys` (`:500-521`): pada dma-buf chunk, `fallocate(FALLOC_FL_PUNCH_HOLE)` diganti menjadi **`memset(backing_base + at, 0, n)`** — memori fisik **tidak pernah dikembalikan ke OS** saat dilepas!
4. **Penonaktifan Write Tracking & ketidakcocokan dengan ARM64 + Mali:**
   - `buffer_cache.cpp:419-427`: Saat `GuestInPlace() == true`, `WriteTracking()` otomatis menjadi **`false`** kecuali `BB_WRITE_TRACKING=1` juga disetel.
   - `runtime/gpu/shim/bbport_guest_hooks.cpp:4-9`: Di ARM64 (`!defined(__x86_64__)`), `BbGuestHooks::Install()` adalah **stub kosong**. Selain itu, seluruh offset fungsi pada `:36-67` dan `buffer_cache.cpp:2045-2048` (`0x2ab7350`, `0x20858a0`) adalah alamat biner **Bloodborne**, bukan Sengoku Basara 4.
   - `buffer_cache.cpp:521-594`: `GuestInPlace()` diputuskan di `:521`, **sebelum** `dense_arenas` ditentukan di `:585`. Tidak ada `DisableGuestInPlace()` saat `dense_arenas == true`!
   - `docs/research/phase3-renderer.md:131-133`: Uji awal `BB_GUEST_GPU_MEMORY=1 BB_GUEST_IN_PLACE=1 BB_PC_MODEL_ANY_GPU=1` di Poco X6 (Turnip) sebelumnya pernah crash karena GPU command write ke alamat di luar arena 40-bit.

### 3.2 Analisis Risiko Mendalam (Adreno/Turnip vs Mali/PanVK)

| Dimensi Risiko | Adreno 710 / Turnip (Poco X6) | Mali / PanVK (G52, G57, G615) | Tingkat Keparahan |
|---|---|---|---|
| **1. Koherensi Cache CPU↔GPU** | `SystemMemoryType` (`bbport_guest_memory.cpp:44`) tidak memeriksa `eHostCoherent`. Di ARM64, jika tipe `HOST_CACHED` Turnip/KGSL tidak `HOST_COHERENT` (tidak disnoop I/O-coherent), CPU menulis ke L1/L2 cache tanpa `vkFlushMappedMemoryRanges`/`DMA_BUF_IOCTL_SYNC` -> GPU membaca data usang (geometri pecah, konstanta basi, tekstur korup). Pada SD 7s Gen 2 perlu dicek dulu di log `B4S: Stream memory` / `vkprobe` apakah tipe cached memiliki bit `COHERENT`. | Banyak kernel Mali (`mali_kbase` / MediaTek) mengekspos `HOST_CACHED` **non-koheren**. Memilihnya tanpa flush eksplisit hampir pasti menyebabkan korupsi grafis parah. | **KRITIS** |
| **2. Bug `dense_arenas` + `WriteTracking=false`** | Turnip mendukung `sparseBinding` (4 GiB arena), jadi `dense_arenas == false`. Namun jika `createBuffer` dengan `eDmaBufEXT` + `eSparseBinding` gagal, `buffer.cpp:206` memanggil `DisableGuestInPlace()` (aman). Yang berisiko: `vkQueueBindSparse` dengan `VkDeviceMemory` dma-buf eksternal jarang diuji di Turnip KGSL -> risiko `VK_ERROR_DEVICE_LOST` / SMMU fault saat binding pertama. | **BUG PASTI RUSAK:** Mali tidak punya sparse (`dense_arenas = true`). `buffer_cache.cpp:521-594` gagal mematikan `GuestInPlace()`, sehingga `WriteTracking()` mati, `EnsureResident` tetap memakai dense VRAM (tidak pernah `BindInPlace`), tetapi tidak ada lagi proteksi halaman untuk mendeteksi tulisan CPU -> render beku/korup + ratusan MiB dma-buf terbuang sia-sia! | **KRITIS (Mali) / TINGGI (Turnip)** |
| **3. Pinning RAM & LMKD (OOM Android)** | Poco X6 punya 8 GB RAM (~3,5–4,5 GB tersedia untuk app). `memfd` biasa bersifat demand-paged, bisa dikompresi zRAM, dan bisa di-`PUNCH_HOLE`. Sebaliknya, dma-buf chunk (`CHUNK = 256 MiB`, atau 1–3 GiB di mode `whole_only`) di-pin penuh di RAM fisik (`VM_PFNMAP`, tak bisa di-swap/zRAM) dan `zero_phys` (`runtime_memory.c:511,517`) memakai `memset` sehingga halaman bebas tak pernah kembali ke Android -> sangat rawan dibunuh `lmkd` saat stage load! | Lebih parah lagi pada HP Mali 4–6 GB RAM (Helio G85/G99): pinning 1–2 GiB dma-buf hampir pasti langsung memicu `lmkd` kill sebelum masuk battle. | **TINGGI** |
| **4. `mmap` dma-buf & `whole_only`** | Jika KGSL/ION menolak `mmap` pada offset 1 MiB, `whole_only = true`. Game melakukan `direct_allocate` besar lalu memetakan sub-rentang di offset non-nol -> `map_phys` (`runtime_memory.c:470`) memanggil `mmap(..., at - r->phys)` yang akan gagal (`MAP_FAILED` / `NO_MEMORY`) saat boot! | Sama; banyak implementasi dma-buf heap Android menolak `pgoff != 0`. | **TINGGI** |
| **5. Race CPU-write vs GPU-read tanpa `BB_HONEST_LABELS`** | Karena `integrated_gpu == true`, `GarlicInVram()` default `false` (`buffer_cache.cpp:409`), sehingga hampir seluruh direct memory di-bind in-place. Tanpa `BB_HONEST_LABELS=1`, end-of-pipe label ditulis setelah host copies selesai (bukan setelah GPU selesai), sehingga CPU game dapat menimpa ring VB/CB dinamis (>128 KiB) di guest RAM saat GPU masih menggambar frame sebelumnya -> ledakan vertex/flicker! | Tidak tercapai karena `dense_arenas`, kecuali dipaksa sparse. | **TINGGI** |
| **6. Ukuran BAR / VA GPU** | **Bukan masalah BAR PCIe:** Adreno & Mali adalah UMA (unified memory, tidak ada aperture BAR 256 MiB seperti GPU diskrit PC). Batasannya adalah `maxMemoryAllocationSize`, `maxBufferSize`, dan ruang VA 39-bit host (`[32, 128) GiB` di `runtime_memory.c:66,529`) serta `MAX_REGIONS = 256`. | Sama (UMA); batasannya adalah RAM fisik + `maxMemoryAllocationSize`. | **RENDAH–SEDANG** |
| **7. Blok non-in-place tanpa Write Tracking** | Memori flexible (`phys >= POOL_SIZE`), blok tak-selaras `block_size`, atau chunk yang gagal `AllocChunk` jatuh ke VRAM (`buffer_cache.cpp:2019`). Tanpa `BB_WRITE_TRACKING=1` dan tanpa `BbGuestHooks`, tulisan CPU ke blok VRAM tersebut tidak pernah diunggah ulang. | — | **SEDANG–TINGGI** |

### 3.3 Rekomendasi Sebelum Uji

1. **Jangan pernah aktifkan di Mali / `dense_arenas`** sebelum menambahkan guard `if (dense_arenas && GuestInPlace()) DisableGuestInPlace();` di `buffer_cache.cpp` (setelah baris 585).
2. **Jangan izinkan memori non-koheren** di `bbport_guest_memory.cpp:44`: tambahkan `vk::MemoryPropertyFlagBits::eHostCoherent` ke `want` sebelum menjadikannya fitur produksi di Android.
3. **Untuk A/B eksperimental di Poco X6 saat ini (tanpa edit kode):** Selalu gabungkan dengan `BB_WRITE_TRACKING=1` pada tahap awal agar blok flexible/unaligned tidak rusak diam-diam, dan pantau `lmkd` (`SYSSTAT=1`).

### 3.4 Rencana A/B yang Aman di Poco X6 (Turnip)

Gunakan `battle_bench.sh` dengan `COOL=40`, `B4S_PRESET=kualitas`, `SYSSTAT=1`, durasi 60–120 detik (mulai dari uji asap 30 detik di Tahap 1):

| Tahap | Label | Env Tambahan | Tujuan & Cek Keamanan |
|---|---|---|---|
| **0 (Pre-check)** | `gip-check` | `B4S_STAGING_CACHED=1` | Cek baris log `B4S: Stream memory: ...`. Pastikan Turnip benar-benar menawarkan tipe `device-local host-visible coherent cached`. Jika tertulis *no cached coherent memory*, **BERHENTI** — `BB_GUEST_IN_PLACE` tidak aman di driver ini. |
| **1 (Smoke + Safe)** | `gip-safe` | `BB_GUEST_GPU_MEMORY=1 BB_GUEST_IN_PLACE=1 BB_PC_MODEL_ANY_GPU=1 BB_WRITE_TRACKING=1 BB_HONEST_LABELS=1` | Cek apakah: (a) `Usable` lolos & apakah jatuh ke `whole_only`, (b) `createBuffer` sparse + `dma-buf` lolos tanpa `DisableGuestInPlace()`, (c) `vkQueueBindSparse` bebas `DeviceLost`, (d) total dma-buf di log (`Guest memory: direct memory ... MiB so far`) tidak memicu `lmkd` (`events.txt` kosong), (e) screenshot `prep.png` & `battle.png` bersih. |
| **2 (Baseline vs GIP)** | `gip-base` vs `gip-on` (ABBA) | Base: default lean; On: Tahap 1 tanpa `BB_HONEST_LABELS=1` (jika Tahap 1 lolos) lalu bandingkan dengan `BB_HONEST_LABELS=1` | Ukur `fps`, `GpuComm us/draw`, `VkRecorder %`, `Buffer bindings: ... MB/frame in place`, dan puncak `MemAvailable` di `sysstat-summary.txt`. |
| **3 (Uji tanpa Write Tracking)** | `gip-nowt` | Tahap 1 dengan `BB_WRITE_TRACKING=0 BB_WRITE_VERIFY=1` | Cek apakah `WriteVerify` melaporkan korupsi pada blok non-in-place (flexible/unaligned). Jika ada mismatch atau artefak, `BB_WRITE_TRACKING=1` **wajib** tetap aktif. |

**Kriteria Lulus / Gagal:**
- **GAGAL keras (rollback segera):** `VK_ERROR_DEVICE_LOST`, `mmap` gagal (`MAP_FAILED`), `lmkd` kill di `events.txt`, `MemAvailable` turun di bawah 700 MiB saat battle, atau artefak vertex/tekstur di `prep.png`/`battle.png`.
- **LULUS:** Tidak ada artefak/crash, `MemAvailable` tetap aman (>1 GiB), dan `GpuComm` + `VkRecorder` turun bersih (fps naik >= +5% pada `B4S_FPS_LIMIT=60`).

---

## Tugas 4 — Rencana A/B Flag TBR (`BB_TBR_HOIST`, `MERGE`, `DEPTHRW`, `DISCARD`) & Deteksi Flicker

### 4.1 Temuan Kode & Hasil Sebelumnya (`file:baris`)

1. **Hasil gagal kombinasi di `docs/research/gpu-time.md:309-316`:**
   - Lengan gabungan `BB_TBR_HOIST=1 BB_TBR_DEPTHRW=1 BB_TBR_MERGE=1 BB_TBR_CLEARATT=1 BB_TBR_STATS=1` (dev20) anjlok ke **16,3 fps** (127/131 sampel <18 fps pada clock normal 2.044 MHz) **dan menimbulkan flicker pada rumput serta bayangan di layar persiapan battle (prep screen)**.
   - Dua rekaman 12 detik pada setelan default tidak menunjukkan flicker (perubahan antar-frame pada area rumput, bayangan tanah, dan langit < 1 level abu-abu).
2. **Data kontrol di `docs/research/poco-runs-2026-12-07.md:77-85`:**
   - Pada Kualitas (`B4S_FPS_LIMIT=60`): `base` 26,5 fps (GPU 37,0 ms), `TU_DEBUG=sysmem` 26,1 fps (GPU 36,0 ms), `BB_TBR_CLEARATT=1` 26,2 fps (GPU 36,3 ms).
3. **Mekanisme & tersangka flicker per flag (`vk_tbr.h`, `vk_tbr_discard.h`, `docs/research/adreno-tbr-audit.md:164-330`):**
   - **`BB_TBR_HOIST=1`:** Memindai rentang indeks vertex untuk V# >128 KiB yang `CPU-modified` dan menyalin hanya irisan terpakai ke `stream_buffer` agar tidak memecah render pass. **Risiko utama:** (a) overhead CPU tambahan di `GpuComm` (`DrawVertexRange` + `SmallGuestCopy`), (b) jika estimasi rentang vertex/baseVertex/restart/stride meleset atau ring wrap bergeser, geometri bergetar/flicker; (c) menyatukan ~170 pass 960×540 memicu Turnip autotuner memindahkan pass dari sysmem ke **GMEM** — jika GMEM bin replay di Adreno 710 (512 KiB GMEM, 1 SP) lebih lambat daripada sysmem, **GPU ms justru melonjak** (menjelaskan anjloknya fps ke 16,3!).
   - **`BB_TBR_MERGE=1`:** Melanjutkan render pass yang dimulai dengan `CLEAR` tanpa menutup-buka pass lagi (`WithoutClears(state)` di `vk_scheduler.h:76-86`). **Risiko:** Relatif aman secara visual, tetapi mengubah cara Turnip melihat pass clear+draw (potensi interaksi LRZ jika clear diikuti draw dengan depth-func berbeda).
   - **`BB_TBR_DEPTHRW=1`:** Mempertahankan layout depth writable (`eDepthStencilAttachmentOptimal`) pada draw read-only agar perubahan `depth_write_enable` tidak memecah pass. **Tersangka kuat #1 untuk flicker rumput/bayangan!** Mengapa? Pada Adreno/Turnip, menggabungkan draw depth-write dan draw `EQUAL`/`LEQUAL` read-only (rumput/foliage/decal) ke dalam satu GMEM pass dengan LRZ aktif dapat memicu inkonsistensi **LRZ (Low-Resolution Z)** atau depth-bias antar-draw di dalam pass yang sama (mirip kasus `B4S_FLOOR_BIAS` di `vk_rasterizer.cpp:5435-5440`), terlebih ketika `TU_DEBUG=sysmem` tidak aktif!
   - **`BB_TBR_DISCARD=1` (`vk_tbr_discard.h:30-233`):** Mempelajari pass depth/stencil yang selalu di-clear sebelum dibaca selama `Threshold = 60` frame berturut-turut, lalu mengganti `storeOp` ke `DONT_CARE`. **Risiko:** Hanya bermanfaat pada pass **GMEM** (nol manfaat di sysmem), dan saat pola frame berubah (transisi kamera/efek), 1 frame pertama sebelum key diblokir akan mengalami `late read` (kedalaman tidak terdefinisi -> flicker 1 frame).

### 4.2 Rencana A/B Satu per Satu (Poco X6, `B4S_PRESET=kualitas`, `B4S_FPS_LIMIT=60`, `COOL=40`)

Gunakan `B4S_FPS_LIMIT=60` agar clock GPU tidak turun saat slack (seperti catatan di `poco-runs-2026-12-07.md:15-16`). Pisahkan **lengan performa** (tanpa `BB_TU_TRACE` dan tanpa `BB_GPU_PROFILE` karena keduanya mengganggu timing) dari **lengan diagnostik**.

**Urutan eksekusi (ABBA untuk lengan performa, diagnostik setelah isolasi):**

| # | Label | Env (`battle_bench.sh` + prep capture) | Tujuan |
|---|---|---|---|
| 1 | `tbr-base-1` | `B4S_PRESET=kualitas B4S_FPS_LIMIT=60` | Baseline bersih (fps, lowest, GpuComm µs/draw, prep burst) |
| 2 | `tbr-hoist` | #1 + `BB_TBR_HOIST=1` | Isolasi HOIST sendiri: apakah fps naik/turun atau muncul flicker? |
| 3 | `tbr-merge` | #1 + `BB_TBR_MERGE=1` | Isolasi MERGE sendiri |
| 4 | `tbr-depthrw` | #1 + `BB_TBR_DEPTHRW=1` | Isolasi DEPTHRW sendiri (tersangka utama flicker rumput/bayangan!) |
| 5 | `tbr-discard` | #1 + `BB_TBR_DISCARD=1 BB_TBR_STATS=1` | Isolasi DISCARD sendiri (pantau `late reads == 0` dan `stored DONT_CARE`) |
| 6 | `tbr-base-2` | #1 (ulang) | Kontrol drift termal / clock big-core |
| 7 | `tbr-hoist-sysmem` | #1 + `BB_TBR_HOIST=1 TU_DEBUG=sysmem` | **Uji hipotesis GMEM vs sysmem:** jika #2 melambat tapi #7 lebih cepat dari #1, terbukti penyatuan pass oleh HOIST membuat Turnip memilih GMEM yang lebih lambat! |
| 8 | `tbr-depthrw-sysmem` | #1 + `BB_TBR_DEPTHRW=1 TU_DEBUG=sysmem` | Jika #4 flicker di GMEM tapi bersih di #8 (`sysmem`), terbukti akar flicker adalah interaksi GMEM/LRZ Turnip (uji lanjut: `TU_DEBUG=nolrz`!) |
| 9 | `tbr-diag-base` | #1 + `BB_TU_TRACE=1 BB_TBR_STATS=1 BB_GPU_PROFILE=2` | Diagnostik: jumlah pass GMEM vs sysmem, alasan autotuner, dan ms per jenis pass pada baseline |
| 10 | `tbr-diag-win` | #9 + setiap flag yang LULUS di #2–#5 | Diagnostik: verifikasi pass/frame turun, mode GMEM/sysmem tiap jenis pass, dan `GPU profile` ms/frame |
| 11 | `tbr-combo` | #1 + semua flag yang LULUS individual (+ `TU_DEBUG=sysmem` jika #7 menang) | Verifikasi kombinasi bebas regresi & bebas flicker (ABBA dengan `tbr-base-3`) |

### 4.3 Kriteria Lulus / Gagal per Flag

| Metrik | Kriteria LULUS | Kriteria GAGAL (Tolak Flag) |
|---|---|---|
| **Visual / Flicker (prep + battle)** | Skor flicker burst prep screen == baseline (tidak ada lonjakan diff antar-frame pada ROI rumput/bayangan; inspeksi visual `prep.png` & `battle.png` bersih) | Muncul flicker rumput/bayangan/UI, atau artefak geometri/depth pada frame mana pun |
| **Performa (fps pada 60-cap, clock sebanding)** | Minimal tidak regresi (`delta >= -0.3 fps`), dan untuk dipromosikan jadi default: **`>= +0.5 fps`** (atau penurunan GPU >= 0,8 ms pada clock setara) | Regresi `> 0.5 fps` (pada `cpu4` cap & suhu board setara) atau `lowest` turun > 2 fps |
| **Biaya CPU `GpuComm`** | Kenaikan `GpuComm us/draw <= +0.5 us/draw` (khusus `HOIST`) | `GpuComm` naik drastis sehingga memindahkan bottleneck ke CPU |
| **Khusus `BB_TBR_DISCARD=1`** | Baris `TBR: BB_TBR_DISCARD` mencatat **`late reads after DONT_CARE 0`** (`0 in the run`) sepanjang transisi menu -> prep -> battle + 120 s battle, **DAN** lengan #10 menunjukkan pass target benar-benar berjalan di GMEM | `late_total > 0`, atau semua pass depth berjalan di sysmem (sehingga DISCARD tidak menghemat bandwidth) |

### 4.4 Metode Deteksi Flicker Otomatis dari Screenshot / Rekaman Frame

Satu buah `prep.png` statis (seperti yang diambil `battle_bench.sh:163`) **tidak bisa mendeteksi flicker** — flicker hanya terlihat sebagai osilasi kecerahan/warna antar-frame berurutan pada area yang seharusnya statis (rumput & bayangan tanah di layar persiapan battle, saat kamera diam).

**Protokol pengambilan & deteksi otomatis:**
1. **Akuisisi burst frame di prep screen (saat karakter & kamera diam, tepat di jeda `sleep 10` sebelum `進軍` pada `battle_bench.sh:162`):**
   - Cara A (terbaik, 30 fps asli): Rekam video 8–10 detik via `screenrecord --bit-rate 16000000 --time-limit 10` (seperti pendekatan `prep_record.sh`), ekstrak seluruh frame PNG dengan `ffmpeg -i prep.mp4 -vsync 0 frame_%04d.png` (menghasilkan ~240–300 frame berurutan).
   - Cara B (ringan tanpa video, khusus `screencap`): Ambil 30 tangkapan `screencap` berjarak ~150–250 ms (`prep_00.png .. prep_29.png`) — cukup untuk menangkap flicker periodik maupun 1-frame flicker berulang (>3 Hz).
2. **Pilih 3–4 ROI tetap (koordinat relatif terhadap 2712×1220 atau ukuran gambar):**
   - `ROI_grass`: petak rumput latar belakang prep screen (bebas animasi UI/karakter).
   - `ROI_shadow`: area bayangan tanah di bawah karakter/latar.
   - `ROI_sky`: area langit (kontrol stabilitas eksposur/kompresi).
   - *(Opsional)* ROI otomatis: masker piksel yang punya standar deviasi temporal rendah di baseline (`std_baseline(x,y) < 2.0`), sehingga UI berkedip dan animasi idle karakter otomatis dikecualikan!
3. **Metrik numerik antar-frame berurutan (`f[t]` vs `f[t-1]` pada kanal luminansi `Y = 0.299R + 0.587G + 0.114B`):**
   - `mean_abs_diff[t] = mean(|Y[t] - Y[t-1]|)` di dalam ROI.
   - `p95_abs_diff[t] = percentile_95(|Y[t] - Y[t-1]|)` di dalam ROI (peka terhadap helaian rumput/tepi bayangan yang berkedip walau luasnya hanya 5–10% ROI).
   - `flicker_sign_flips`: fraksi piksel di ROI yang mengalami pola osilasi bolak-balik `sign(Y[t] - Y[t-1]) == -sign(Y[t-1] - Y[t-2])` dengan amplitudo `>= 6` level abu-abu (membedakan flicker sejati dari gerakan pan lambat / efek angin halus!).
4. **Ambang lulus/gagal (terkalibrasi terhadap baseline `gpu-time.md:315-316` di mana baseline berubah `< 1.0` level abu-abu):**
   - **BERSIH (PASS):** `max_t(mean_abs_diff[t]) < 1.5` level abu-abu, `max_t(p95_abs_diff[t]) < 4.0`, dan `flicker_sign_flips < 0.2%` piksel ROI.
   - **FLICKER TERDETEKSI (FAIL):** `max_t(mean_abs_diff[t]) >= 2.5`, ATAU `p95_abs_diff[t] >= 8.0` pada >= 2 frame, ATAU `flicker_sign_flips >= 1.0%` piksel ROI. Jika gagal, skrip otomatis menyimpan pasangan `frame_t.png`, `frame_t+1.png`, dan heatmap `|Y[t+1] - Y[t]| * 8` untuk inspeksi visual cepat.

---

## Tugas 5 — Diagnostik Mali (Mali-G52 Hang & Mali-G615 Layar Hitam)

### 5A. Mali-G52 + PanVK faux123 v1.1.9 (Hang saat Masuk Battle Hilang; Battle 4–12 fps)

#### Temuan Kode untuk Keempat Flag (`file:baris`)

Mari petakan efek pasti dari keempat env var yang menghilangkan hang saat masuk battle:

| Env Var | Lokasi Kode | Efek Konkret pada Path Present & Sinkronisasi |
|---|---|---|
| **`B4S_LOW_LATENCY=0`** | `runtime/gpu/shim/b4s_pacing.cpp:286-331`, `vk_swapchain.cpp:80-83, 770-787, 860`, `vk_presenter.cpp:1003-1019`, `core/libraries/videoout/driver.cpp:886-897` | Default sejak dev25 (`2026-12-07`) adalah **`ON`**. Mematikannya mengubah **4 hal besar sekaligus**: (1) `ExtraSwapchainImages()` kembali dari `0` -> `1` (`minImageCount + 1` gambar swapchain, bukan minimum ketat), (2) `PresentModeRequest` tidak lagi otomatis meminta `MAILBOX`/`FIFO_RELAXED`, (3) `BB_FRAMES_AHEAD` kembali dari `1` -> `2`, (4) `driver.cpp:888-892` tidak lagi menahan `GpuComm` di `g_inflight_cv.wait_for(100ms)` dan `NoDisplayHold()` kembali `false`. |
| **`B4S_PRESENT_MODE=fifo`** | `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp:768-787` | Memaksa `VK_PRESENT_MODE_FIFO_KHR` meskipun `B4S_LOW_LATENCY=1` meminta `mailbox`/`fifo_relaxed` atau `fps_limit` > 60 meminta `immediate`. |
| **`PANVK_WSI_SW_CACHED=1`** | Driver Mesa PanVK fork **faux123** (tidak ada di source repo B4S) | Memaksa jalur alokasi/mapping WSI Android gralloc software-cached/linear pada PanVK Bifrost (menghindari masalah sync/AFBC/handle pada WSI gralloc Mali-G52 — catatan terkait di `vk_swapchain.cpp:354-356` menyebut Mali-G52 PanVK pernah mengalami `ErrorInvalidExternalHandle`). |
| **`B4S_PRESENT=legacy`** | `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp:70-80, 111-115, 884-900, 1271-1452, 1962-1965` | (1) Mematikan `B4S_UPSCALE=gsr` (`:111-115`), (2) Memungkinkan FSR 1 / RCAS / FXAA berjalan pada ukuran permukaan layar penuh (bukan `game_image_size` seperti mode `fast`), (3) Membuat `frame->image` berukuran aspect-fit permukaan sehingga `vkCmdBlitImage` (`:1412`) menjadi 1:1 tanpa penskalaan dan tanpa `RecreateFrame()` saat ukuran game berubah. |

#### Analisis: Mana yang Paling Mungkin Mencegah Hang & Mengapa?

1. **Tersangka Utama #1 (Paling Mungkin): Kombinasi `B4S_LOW_LATENCY=0` + `B4S_PRESENT_MODE=fifo`**
   - Saat `B4S_LOW_LATENCY=1` (default dev25+), kode otomatis memilih **`MAILBOX` (atau `FIFO_RELAXED`)** (`b4s_pacing.cpp:326`) **sekaligus** memangkas `image_count` swapchain ke **`capabilities.minImageCount`** tanpa buffer ekstra (`vk_swapchain.cpp:860`, biasanya hanya 2 gambar!).
   - Saat masuk battle di Mali-G52 (GPU Bifrost 2-core yang berjalan 4–12 fps, yakni **80–250 ms/frame**, dengan lonjakan frame pertama 500–2000 ms saat compile/upload), kombinasi `MAILBOX`/`FIFO_RELAXED` + `minImageCount` tanpa buffer cadangan + `acquireNextImageKHR(..., UINT64_MAX)` (`vk_swapchain.cpp:490`) + `PresentTimesInfoGOOGLE` (`desiredPresentTime = now`, `vk_swapchain.cpp:80-83`) sangat rentan memicu:
     - **Deadlock/starvation pada `vkAcquireNextImageKHR(UINT64_MAX)`** atau konflik release-fence antara PanVK faux123 WSI dan Android BufferQueue ketika semua gambar sedang dipegang compositor/GPU; atau
     - **Timeout Job Manager / `VK_ERROR_DEVICE_LOST`** pada antrean tunggal Mali-G52 ketika `BB_PRESENT_UNLOCKED=2` + `MAILBOX` menumpuk submission present di belakang frame battle pertama yang berat.
   - Mengembalikan `B4S_PRESENT_MODE=fifo` dan `B4S_LOW_LATENCY=0` memberi `minImageCount + 1` buffer di mode WSI Android yang paling matang (`FIFO`) dan menghilangkan ketegangan sinkronisasi tersebut.

2. **Tersangka #2 (Kuat, level driver WSI):** **`PANVK_WSI_SW_CACHED=1`**
   - Pada Mali-G52 (Bifrost) dengan kernel MediaTek `mali_kbase`, jalur WSI default PanVK dapat memicu fault MMU / job-slot hang saat mengakses buffer gralloc yang terkompresi/uncached di bawah beban memori tinggi saat masuk battle. Flag ini menangani masalah tersebut langsung di sisi driver faux123.

3. **Tersangka #3 (Paling Kecil untuk hang, TAPI tersangka utama battle 4–12 fps!):** **`B4S_PRESENT=legacy`**
   - Satu-satunya mekanisme di mana `B4S_PRESENT=legacy` bisa mencegah hang adalah jika `B4S_UPSCALE=gsr` aktif (dinonaktifkan di `vk_presenter.cpp:111`) atau jika blitter PanVK Bifrost hang khusus pada *scaled* `vkCmdBlitImage` (`game_image_size` -> `extent`).
   - **Dampak sampingan serius:** `B4S_PRESENT=legacy` mengaktifkan kembali FSR 1 / RCAS / FXAA pada resolusi layar penuh (`vk_presenter.cpp:884-900, 1962`), yang di Adreno 710 saja memakan ~4,3 ms/frame (`phase3-renderer.md:188-190`), dan di Mali-G52 (jauh lebih lemah daripada Adreno 710) bisa memakan **25–50+ ms/frame** sendiri — ikut menekan battle ke 4–12 fps!

#### Langkah Uji Isolasi Cepat di Mali-G52 (3 Run)

| Run | Env | Kesimpulan Jika Tidak Hang |
|---|---|---|
| **M1** | `B4S_PRESENT_MODE=fifo B4S_LOW_LATENCY=0 PANVK_WSI_SW_CACHED=1` *(tanpa `B4S_PRESENT=legacy`!)* | `legacy` tidak diperlukan untuk mencegah hang -> langsung pulihkan fps battle secara signifikan (hindari FSR/RCAS resolusi penuh!). Jika tetap hang di M1, coba `B4S_UPSCALE=blit` + permukaan "Sama dengan game" (blit 1:1 tanpa `legacy`). |
| **M2** | `B4S_PRESENT_MODE=fifo B4S_LOW_LATENCY=0` *(tanpa `PANVK_WSI_SW_CACHED=1`)* | Jika lolos -> akar hang 100% di `B4S_LOW_LATENCY=1` (`MAILBOX`/`minImageCount`). Jika hang -> `PANVK_WSI_SW_CACHED=1` wajib dipertahankan di profil PanVK Bifrost. |
| **M3** | `B4S_PRESENT_MODE=fifo PANVK_WSI_SW_CACHED=1` *(biarkan `B4S_LOW_LATENCY=1`)* | Memisahkan apakah cukup `B4S_PRESENT_MODE=fifo` atau benar-benar butuh `B4S_LOW_LATENCY=0` (`minImageCount + 1`). |

*(Catatan tambahan untuk 4–12 fps di Mali-G52: pastikan `B4S_TEX_MEM=low`, `B4S_PRESET=superringan` + bayangan mati, resolusi layar "Sama dengan game", dan setelah Tugas 1 diterapkan, uji `B4S_ARENA_MB=16`.)*

---

### 5B. Mali-G615 MC2 (Helio G100 / Infinix X6876) + Mesa PanVK v26.3.1 (30 fps, Suara Normal, Layar Hitam)

#### Temuan Kode & Perbedaan Kunci vs Mali-G57 + faux123 (`file:baris`)

1. **Perbedaan arsitektur & driver yang krusial:**
   - Mali-G57 (Helio G99) memakai **Valhall v9 (JM)** + fork **PanVK faux123** (memiliki patch WSI Android khusus, termasuk env `PANVK_WSI_SW_CACHED=1`).
   - Infinix X6876 dengan **Mesa PanVK v26.3.1** (upstream Mesa 26.x, jalur CSF/Valhall v10 pada G615): **env `PANVK_WSI_SW_CACHED=1` adalah milik fork faux123 dan diabaikan total (no-op) oleh Mesa upstream!** Jadi wajar jika layar tetap hitam meski keempat env Mali-G52 dipasang.
2. **Temuan eksplisit pada `runtime/gpu/shadps4/video_core/host_shaders/post_process.frag:38-45`:**
   - Kode terkini sudah memiliki catatan: *"B4S, 2026-12-07: the picture leaves opaque. The game's display buffer often has alpha 0, and a compositor that honours it (a Mali-G615 with PanVK: sound, black screen) shows the black behind."* dan kini menulis `vec4(..., 1.0)`.
   - Namun jika layar **masih hitam** bahkan dengan fix `post_process.frag` (atau di build sebelum fix itu ter-rebuild SPIR-V-nya), ada 5 mekanisme lain di kode present & WSI yang harus dibedakan secara sistematis!
3. **Titik-titik rentan di kode present (`vk_swapchain.cpp`, `vk_presenter.cpp`, `pp_pass.cpp`, `GameActivity.java`):**
   - `vk_swapchain.cpp:691-697`: Memilih `eB8G8R8A8Unorm` **atau** `eR8G8B8A8Unorm` tergantung urutan pertama yang dikembalikan `getSurfaceFormatsKHR`.
   - `vk_swapchain.cpp:286-287`: `imageUsage = eColorAttachment | eTransferSrc | eTransferDst`.
   - `vk_swapchain.cpp:872-878`: Memaksa `preTransform = eIdentity` meski `currentTransform` layar adalah `ROTATE_90`, lalu `KeepSuboptimal()` (`:115-121, 618-620`) mengabaikan `VK_SUBOPTIMAL_KHR`.
   - `vk_swapchain.cpp:881-884`: Memilih `eOpaque`, fallback ke `eInherit` jika driver tidak mengiklankan `eOpaque`.
   - `vk_presenter.cpp:1370-1452`: Jalur blit memakai `vkCmdBlitImage` ke `swapchain_image` (transisi `eUndefined -> eTransferDstOptimal -> ePresentSrcKHR`) dengan flag `vk::DependencyFlagBits::eByRegion` pada stage `eTransfer` (`:1394, 1410, 1451`).
   - `vk_presenter.cpp:1509-1558`: Default `BB_PRESENT_UNLOCKED=2` hanya menunggu frame **sebelumnya**, dan menyerahkan sinkronisasi blit frame **saat ini** sepenuhnya ke binary semaphore `present_ready[image_index]` (export Android `sync_fd` di PanVK v26.3.1)! Sedangkan `BB_PRESENT_UNLOCKED=1` (`:1533-1542`) memanggil `vkWaitForFences(frame->present_done)` **sebelum** `vkQueuePresentKHR`.
   - `GameActivity.java:354-357`: `mSurface.getHolder().setFixedSize(width, lines)` mengubah ukuran BufferQueue ketika resolusi tampilan bukan "Asli layar".

#### Tabel Hipotesis & Tes Pembeda (Golden Test -> Isolasi)

**Langkah 0 — GOLDEN TEST (Memisahkan "Render GPU Rusak" vs "WSI/Present Rusak"):**
- Jalankan dengan **`BB_FINAL_DUMP_TRIGGER`** (atau tekan shortcut screenshot internal yang memanggil `CaptureScreenshot` di `vk_presenter.cpp:457-518`) **DAN** ambil screenshot Android (`screencap` / tombol power+vol down), **PLUS** aktifkan FPS overlay (`BbOverlay::Visible()`).
  - **Jika dump internal (`frame->image`) BERISI GAMBAR GAME NORMAL, tetapi layar HP hitam:** Masalah **100% pada tahap Present/WSI/Swapchain** (Hipotesis H1–H5 di bawah).
  - **Jika dump internal (`frame->image`) SUDAH HITAM:** Masalah terjadi **sebelum present** di rendering GPU PanVK v26.3.1 (Hipotesis H6).
  - **Jika FPS overlay (`BbOverlay::Render`, `vk_presenter.cpp:1454`) TERLIHAT di layar tetapi latar game hitam:** Swapchain & SurfaceFlinger bekerja! Masalah spesifik di `pp_pass` / `blitImage` / alpha `frame->image` (H1 atau H5).

| ID | Hipotesis | Mekanisme Teknis | Tes Pembeda di HP (Env / Opsi) | Jika Tes Memunculkan Gambar -> Diagnosis & Fix |
|---|---|---|---|---|
| **H1** | **Alpha = 0 + `COMPOSITE_ALPHA_INHERIT`** | `vk_swapchain.cpp:881-884` jatuh ke `eInherit`, SurfaceFlinger Infinix XOS mem-blend alpha=0 menjadi transparan ke latar hitam. (Di build lama sebelum patch `post_process.frag:44`, atau jika `view_info.mapping.a = eOne` diabaikan PanVK). | (a) Pastikan build memuat SPIR-V baru dari `post_process.frag` (`alpha = 1.0`); (b) Nyalakan FPS overlay (`BbOverlay`). | Terbukti masalah alpha. Pastikan `post_process_frag.h` ter-regenerasi dan pertimbangkan `PixelFormat.RGBX_8888` pada `SurfaceHolder` di `GameActivity.java`. |
| **H2** | **AFBC / Tiling / Gralloc Modifier Mismatch (Mesa PanVK v26.3.1 vs MediaTek Gralloc)** | Mesa PanVK upstream mengaktifkan AFBC atau layout `U_INTERLEAVED` yang tidak sinkron dengan ekspektasi MediaTek gralloc/HWC saat `VK_ANDROID_native_buffer` diimpor; `PANVK_WSI_SW_CACHED=1` tidak dikenal Mesa upstream. | **`PAN_MESA_DEBUG=noafbc`** (uji juga **`PAN_MESA_DEBUG=noafbc,linear`**). | **Terbukti AFBC/tiling mismatch!** Setel `PAN_MESA_DEBUG=noafbc` otomatis di launcher saat mendeteksi PanVK v26+/Valhall v10. |
| **H3** | **Bug `present_ready` Sync-FD / CSF Cache Flush sebelum Present** | Dengan `BB_PRESENT_UNLOCKED=2`, `vkQueuePresentKHR` menyerahkan buffer sebelum blit selesai, bergantung pada `sync_fd` dari `present_ready` semaphore. Jika PanVK v26.3.1 CSF gagal mengekspor fence atau belum mem-flush L2 GPU ke DRAM scanout, SurfaceFlinger membaca buffer kosong/hitam. | Uji **`BB_PRESENT_UNLOCKED=1`** (memaksa `vkWaitForFences(frame->present_done)` sebelum `presentKHR`) dan uji **`PAN_MESA_DEBUG=sync`**. | **Terbukti bug sinkronisasi / flush CSF PanVK!** Gunakan `BB_PRESENT_UNLOCKED=1` (+ `PAN_MESA_DEBUG=sync` jika masih kurang) sebagai fallback untuk PanVK v26.3.1. |
| **H4** | **Bug `vkCmdBlitImage` ke WSI Swapchain Image** | `vk_presenter.cpp:1412` menyalin ke `swapchain_image` via `vkCmdBlitImage` (transfer stage + `eByRegion`), bukan render pass. Jika PanVK v26.3.1 punya bug blitter/decompress pada WSI `AHardwareBuffer`, hasilnya hitam sementara draw fragment ke swapchain berhasil. | Uji **`B4S_PRESENT=fast B4S_UPSCALE=gsr`** (mengganti `blitImage` dengan fragment shader pass langsung ke `swapchain.ImageView()`, `vk_presenter.cpp:1281-1368`). | **Terbukti bug `vkCmdBlitImage` ke WSI di PanVK!** Gunakan fragment pass (GSR atau fullscreen blit-shader) untuk menulis ke swapchain di PanVK. |
| **H5** | **Format Swapchain (`BGRA8` vs `RGBA8`), `preTransform`, atau `setFixedSize`** | (a) `vk_swapchain.cpp:693` bisa memilih `B8G8R8A8_UNORM` yang ditolak diam-diam oleh HWC MediaTek; (b) `preTransform = IDENTITY` + `KeepSuboptimal()` (`:618`) atau `setFixedSize` (`GameActivity.java:356`) membuat HWC salah crop/rotasi. | (a) Setel tampilan launcher ke **"Asli layar"** (mematikan `setFixedSize`); (b) Uji **`BB_PRESENT_SUBOPTIMAL=recreate B4S_PACE=0`**; (c) Tambahkan 1 baris log di `Swapchain::Create` untuk mencetak `format`, `colorSpace`, `transform`, `surface_transform`, `composite_alpha`, `extent`, `present_mode`. | Jika "Asli layar" atau `recreate` memunculkan gambar -> masalah `setFixedSize` / `preTransform`. Jika log menunjukkan `B8G8R8A8_UNORM` di Android -> balik prioritas `FindPresentFormat` agar memilih `eR8G8B8A8Unorm` lebih dulu di Android! |
| **H6** | **Rendering GPU Sebelum Present Sudah Hitam (PanVK CSF v26.3.1)** | Jika Golden Test `BB_FINAL_DUMP_TRIGGER` juga hitam (termasuk logo Capcom / `op_01.mp4`): bug di `PostProcessingPass` (`pp_pass.cpp:153` dynamic rendering + `pushDescriptorSetKHR` + `cullMode=eBack`), atau `eMutableFormat`, atau shader compiler PanVK Valhall v10 (mis. subgroup / FP16). | (a) Cek apakah video pembuka (`op_01.mp4`) & logo Capcom juga hitam; (b) Uji `PAN_MESA_DEBUG=noafbc,sync` + `B4S_NO_SUBGROUP=1` (jika tersedia) + bandingkan driver PanVK **faux123** vs **Mesa v26.3.1** di HP yang sama (jika kompatibel dengan G615). | Jika `frame->image` hitam tetapi logo/movie ada di `BB_PRESENT_DUMP_TRIGGER` (`vk_presenter.cpp:839`, sebelum `pp_pass`) -> bug spesifik di `PostProcessingPass`! |

#### Urutan Praktis Uji di Infinix X6876 (Minim Bolak-Balik dengan Tester)

1. **Paket Uji 1 (langsung tes 3 tersangka WSI terkuat sekaligus):**
   - Resolusi tampilan launcher: **"Asli layar"**, FPS overlay **ON**, dengan env:
     `PAN_MESA_DEBUG=noafbc,sync BB_PRESENT_UNLOCKED=1 B4S_UPSCALE=gsr B4S_PACE=0`
   - **Jika layar langsung tampil:** Masalah 100% terkonfirmasi di WSI/PanVK! Lalu matikan satu per satu (`noafbc`, `sync`, `BB_PRESENT_UNLOCKED=1`, `gsr`, "Asli layar") untuk menemukan flag tunggal penyebabnya.
2. **Paket Uji 2 (jika Paket 1 masih hitam):**
   - Pastikan build mengandung `post_process.frag` terbaru (alpha = `1.0`) dan jalankan dengan `BB_PRESENT_DUMP_TRIGGER` + `BB_FINAL_DUMP_TRIGGER` (atau capture `Screenshot` internal) + `BB_PRESENT_SUBOPTIMAL=recreate`.
   - Periksa 2 file dump:
     - `present_dump` ada gambar, `final_dump` hitam -> bug di `PostProcessingPass` (`pp_pass.cpp`).
     - `final_dump` ada gambar, layar tetap hitam -> bug di format swapchain (`B8G8R8A8` vs `R8G8B8A8`) atau SurfaceView/HWC Infinix XOS (perlu log `Swapchain::Create` & `dumpsys SurfaceFlinger` untuk layer `SurfaceView`).
     - Keduanya hitam -> bug di rendering PanVK v26.3.1 CSF sebelum present (cek `game.log` untuk error kompilasi shader / `ErrorDeviceLost` / `invalid view; using fallback` di `vk_presenter.cpp:826`).
