# Pengumuman: driver malisx2 untuk HP Mali (2026-12-10)

Draft untuk grup tester. Dasar: README malisx2 (tabel GPU) + log tester B4S 2026-12-09/10 (F:\log sumeragi\tester\_STATUS.txt).

| Keluarga malisx2 | GPU | Vulkan | Untuk B4S | Data B4S |
|---|---|---|---|---|
| v7 | G31, G51, G52, G76 | 1.1 | tidak bisa (B4S butuh Vulkan 1.3) | — |
| v9 | G57, G68, G77, G78 | 1.3 | disarankan | G57 X6853: battle 20.6 vs 8.9 fps (PanVK faux), glitch hilang; G68 CPH2603: median 28; G68 X6815D (0.6.2): tanpa crash |
| v10 | G310, G510, G610, G710 | 1.3 | bisa dicoba | belum ada |
| v11 | G615, G715 | 1.3 | bisa dicoba | belum ada |
| v12 | G620, G720 | 1.3 | bisa dicoba | belum ada |
| — | G71, G72, G925 dan yang lebih baru | — | tidak didukung | G925: pakai PanVK G925 v0.003 |

```
📢 Driver baru untuk HP Mali: malisx2 0.7.0

Tester Mali-G57 (Helio G99) mencoba malisx2 di B4S: battle naik dari ~9 ke ~21 fps, dan glitch di layar hilang. Di Mali-G68 juga stabil (~28 fps).

📥 Download: https://github.com/bmdhacks/malisx2/releases/download/v0.7.0/malisx2-0.7.0-7ff78affed.zip
Pasang: Pengaturan › Driver GPU › impor file, pilih zip-nya (tidak perlu diekstrak). Butuh B4S 1.1.0 atau lebih baru.

✅ Cocok untuk GPU Mali:
• G57, G68, G77, G78 → DISARANKAN (sudah teruji di B4S)
• G610, G710, G615, G715, G720, G620 → bisa dicoba (didukung malisx2, belum ada log B4S, mohon kirim log)

❌ Tidak bisa:
• G52, G76, G51, G31 → malisx2 hanya Vulkan 1.1 di GPU ini, B4S butuh Vulkan 1.3. Tetap pakai PanVK faux123 v1.1.9
• G925 (Dimensity 9500) → pakai PanVK G925 v0.003
• G71, G72 → tidak didukung

⚠️ Penting:
• Sesi pertama setelah ganti driver akan tersendat ("slowmo lalu cepat lagi") karena semua shader disusun ulang untuk driver baru. Main 1–2 sesi, setelah itu jauh lebih halus.
• Jangan tutup game saat loading awal.
• Kalau lebih buruk, kembali ke driver sebelumnya di Pengaturan › Driver GPU (driver lama tetap terpasang).

🧾 Setelah sesi kedua: Pengaturan › Lanjutan › Kirim Log. Sebutkan HP, GPU, preset, dan perbandingan dengan driver sebelumnya.
```
