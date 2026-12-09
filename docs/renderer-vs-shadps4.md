# Renderer B4S-Android vs shadPS4

Ringkasan 2026-12-09. Renderer B4S (`runtime/gpu/`) turun dari shadPS4 lewat port PC krixsan:

```
shadPS4 (emulator PS4 umum, PC)  →  port PC Basara 4 Sumeragi (krixsan: jembatan ke game, "bbport", BB_*)
                                  →  B4S-Android (HP Android, GPU mobile: perubahan bertanda "B4S", B4S_*)
```

Di kode: 107 file di `runtime/gpu/shadps4/` punya perubahan bertanda `B4S`; ada 114 sakelar `B4S_*` dan 238 sakelar
`BB_*` (sebagian besar dari port PC) di `runtime/gpu/`.

## Yang tetap sama (inti shadPS4)

- Pemroses perintah GPU PS4 (PM4, `amdgpu/liverpool.cpp`).
- Penerjemah shader GCN → SPIR-V (`shader_recompiler/`, sirit).
- Cache buffer dan tekstur (de-tiling, format), cache pipeline.
- Backend Vulkan (rasterizer, scheduler, presenter), termasuk FSR dari shadPS4.

## Perbedaannya

| Aspek | shadPS4 | B4S-Android |
|---|---|---|
| Tujuan | Emulator PS4 umum, banyak game | **Hanya** Sengoku Basara 4 Sumeragi v1.02 |
| Platform | PC: Windows, Linux, macOS | **HP Android arm64** |
| GPU sasaran | GPU desktop (NVIDIA, AMD, Intel) | **GPU mobile tile-based:** Adreno, Mali, Xclipse |
| Cara jalan game | Kode x86-64 PS4 jalan langsung di CPU PC | Kode game **direkompilasi ke arm64** (librecomp.so) + FEX; renderer menerima perintah lewat hook Gnm dari port PC |
| Driver | Driver Vulkan sistem | **Driver bisa diganti tanpa root** lewat libadrenotools: Turnip, PanVK, radv-xclipse (`b4s/vk_driver.c`) |
| Bagian x86 di renderer | Xbyak (kode x86 untuk SRT walker), intrinsik x86 | **VM bytecode** pengganti Xbyak (`compat/srt_vm`), intrinsik x86 diganti, sinyal arm64 |
| Film | FFmpeg | **MediaCodec Android** + watchdog decoder + klip lewati untuk film hilang |
| Tekstur BC | Didukung semua GPU desktop | Banyak GPU HP tidak punya BC: **dikonversi ke EAC/ETC2** di GPU (Mali, Xclipse driver Samsung) |
| Memori tekstur | VRAM besar | **Level mip teratas dibuang** saat RAM sempit (`B4S_TEX_MEM`), eviction VRAM ke RAM sistem |
| Biaya CPU per gambar | CPU desktop kuat | Dioptimalkan untuk CPU HP: **persiapan draw paralel** (DrawPrep×4, DrawScan, VkRecorder), cache descriptor, dedup perintah yang sama (`BB_REC_DEDUP`), memo stream |
| Render pass | Sesuai PC | Disesuaikan GPU tile-based (mis. overlay hanya menggambar area bar), resolusi dikurangi lewat patch game per preset |
| Bug driver HP | Tidak relevan | Perbaikan khusus: NaN warna jadi 0 di Mali (`B4S_NAN_EXPORT`), batas level view tekstur, surface Mali maks 1080 baris (`B4S_MALI_SURFACE`), flag BC Xclipse (`B4S_XCLIPSE_BC`) |
| Macet GPU | Tidak ada pemulihan khusus | **Penjaga macet:** deteksi GPU tertahan + snapshot thread, tunggu label pakai futex, lepas tunggu buffer layar setelah 200 ms, breadcrumb untuk menemukan draw yang macet, log driver saat device lost |
| Pacing layar | Vsync PC | **Batas fps 30/60** mengikuti refresh HP (display timing, Choreographer), **mode latensi rendah**, ADPF |
| Peningkat gambar | FSR | FSR + **Snapdragon GSR** + **frame generation** (lsfg-vk dengan Lossless.dll pemain) |
| Overlay | ImGui (menu lengkap) | ImGui hanya penghitung fps, bar performa dan notifikasi; menu ≡ dan tombol sentuh memakai **view Android** |
| Diagnostik | Log umum | Statistik per 5 detik (fps, draw/frame, µs per draw), log driver, laporan crash, Kirim Log |

## Intinya

shadPS4 adalah emulator umum yang mengandalkan PC kuat. B4S mengambil inti renderernya, lalu:
1. **memindahkannya ke Android/arm64** (tanpa x86, driver bisa diganti, film lewat MediaCodec);
2. **mengecilkan beban** untuk HP (persiapan draw paralel, cache, resolusi lewat patch game);
3. **menambal sifat GPU dan driver HP** (BC → EAC/ETC2, NaN di Mali, surface Mali, bug Turnip/PanVK);
4. **menjaga game tetap jalan** saat GPU HP macet, dan mencatat cukup info untuk memperbaikinya dari log tester.

Karena khusus satu game, B4S juga bisa memakai trik yang tidak mungkin di emulator umum, seperti menambal kode game
untuk resolusi, bayangan, pantulan air dan HUD.
