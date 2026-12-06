# Fast loading straight from the .pkg files (PKGFAST, 2026-12-06)

Players who use the launcher's **Baca langsung** mode (the game read from their .pkg files, no unpacking) report
slower loading than the extracted folder. This round measures where a package read spends its time, adds
counters that a tester's game.log will show, and adds four ways to make it faster, each behind its own switch.

Nothing here was run on a phone yet. The numbers are from the owner's PC, reading the owner's own packages in
place (`F:\[SuperPSX]-…CUSA01159…Game….pkg` + the v1.02 update), with the index made by `PkgTest index`
(`F:\PS4\pkgtest\game.idx`, outside the repository). No game data is in git or in the APK.

## What a read costs today

`runtime/b4s/pkgfs.c` serves every read of a game file by:

1. **pread** of the stored bytes from the package (the player's file: a SAF descriptor or an `/sdcard` path),
   rounded out to whole 0x1000-byte sectors;
2. **AES-XTS** decryption of those sectors (ARMv8 crypto instructions on the phone);
3. **inflate** (zlib) for the blocks the PFSC image stores compressed, else a copy;
4. a copy into the game's buffer. Reads that start or end inside a 64 KiB block decode that whole block into a
   4 MiB cache (64 blocks), so the next read of the same block is a copy.

Whole runs of blocks go straight into the game's buffer (32 blocks per pread). Everything happens on the game's
own reading thread, one step after the other: the next pread starts only after the last block was decoded.

### The game's reads

From the Poco X6's own logs in extracted mode (`build/phone-logs/20261206-t23-base/game.log`, "guest file
reads" every 5 s during the loads): **13-29 MB/s, 100-220 reads per second, ~120-130 KB per read**, and the
reads take only **32-65 ms of each second**. The loader is busy with the data it read, not with reading: in
extracted mode the read calls are 3-6 % of a load. In battle the game keeps streaming at ~80-110 KB per read.

The host benchmark replays that shape (`tools/bench/pkgfs_scenes.txt`): per file a 16-byte header, an 8 KB
table, then pieces of 32-256 KB in order, for three scene loads: **title** (102 MB: title.arc, game_common.arc,
the font, …), **menu** (104 MB: config, charSelTex, battle_prepare, with the character-select movie streaming
beside it) and **battle** (152 MB: stage 11 and its 61 MB area archive, two characters, pause/HUD, event voices).
Those archives are 97-99 % raw blocks: only 25-39 blocks per scene are compressed.

### Measured split (host, i5-13400, WSL; `tools/bench/pkgfs_bench.sh`)

**CPU only** (`--mem`: the package bytes served from memory, as on a phone whose page cache holds them), old
reader (zlib), per scene:

| Scene | MB | game reads | preads | wall | pread (memcpy) | AES | inflate | the rest (copies, cache) |
|---|---|---|---|---|---|---|---|---|
| title | 102.0 | 695 | 1,141 | 29-31 ms | 5-6 ms | 12-13 ms | 6 ms (29 blocks) | ~7 ms |
| menu | 104.0 | 712 | 1,179 | 31 ms | 5 ms | 12 ms | 9-10 ms (39 blocks) | ~5 ms |
| battle | 152.2 | 1,081 | 1,755 | 38-39 ms | 7-8 ms | 19 ms | 4-5 ms (25 blocks) | ~8 ms |

So on a desktop core the decoding is **~0.3 ms per MB**: AES-NI at ~8 GB/s, zlib at ~330 MB/s of output (but on
only 2-3 % of the blocks; one compressed block costs as much as ~25 raw ones). A phone core is slower; a rough
estimate for the X6 (Cortex-A78 big cores, A55 little cores; not measured) is 1-3 ms per MB on a big core and 3-6
on a little one. The extracted mode's read calls cost ~2-3 ms per MB on the X6 (65 ms for 28.8 MB, 34 ms for 13.4 MB). **The CPU
work alone can at most double the read time, and the read time is a small part of a load**, so it does not
explain loads that players notice as slow.

**From the files** (the packages read through WSL's drvfs, ~0.35 ms per pread: a slow, latency-bound path like
Android's FUSE `/sdcard`), same scenes, round 1 / round 2:

| Arm | title | menu | battle |
|---|---|---|---|
| old reader (zlib, 1,141-1,755 preads) | 433 / 517 ms (236 / 197 MB/s) | 420 / 535 ms | 593 / 875 ms (256 / 174 MB/s) |
| I/O share of the read calls | 407 of 433 ms (94 %) | 395 of 420 ms | 561 of 593 ms |
| extracted folder, warm (the target) | 464 ms (220 MB/s) | 295 ms (353 MB/s) | 437 ms (349 MB/s) |

Here 94-96 % of the read time is **waiting for pread**, and the package path makes **1.6 preads per game read**
(a partial block at each end is decoded separately), all of them in a row on the game's thread.

**Conclusion.** The cost of a package read on a slow storage path is the number of synchronous preads and the
time the game's thread waits for each, not the AES or zlib work. The fixes that matter are fewer, larger preads
done ahead of the game and off its thread (read-ahead), and not reading the package again at all (the disk
cache). A faster inflate helps the CPU part (compressed blocks are 25× the cost of raw ones) and is free.

What the phone's I/O path really costs is still unknown: a SAF descriptor from the system picker may reach the
file system directly or through MediaProvider's FUSE daemon, depending on the provider and the Android version.
The new counters answer that from a tester's game.log (the `I/O` part of each `pkgfs load` line).

## The changes and their switches

All in `runtime/b4s/pkgfs.c` (one file, as before; `pkgfs.h` unchanged except its comment). The environment is
read once when the reader starts; env.txt wins over the launcher as usual.

| Switch | Default | What it does |
|---|---|---|
| `B4S_PKG_STATS=1` (or `BB_FRAME_STATS=1`; `=0` off) | off | every 5 s while reading, a `pkgfs stats` line; after each loading burst a `pkgfs load #n` line (below) |
| `B4S_PKG_TRACE=1` | off | one `pkgfs trace: <tid> <path> <offset> <size> <result> <µs>` line per read, for `pkgfs_bench --trace` |
| `B4S_PKG_INFLATE=libdeflate\|zlib` | **libdeflate** (when built with it) | compressed blocks through libdeflate's whole-buffer decoder; anything it refuses goes to zlib as before |
| `B4S_PKG_THREADS=N` (0-4) | 0 | a pool of decode threads; `B4S_PKG_THREADS_CORES=little` (default) / `big` / `any` pins them |
| `B4S_PKG_PARALLEL_MIN_KB` / `_CHUNK_KB` | 512 / 256 | a read of at least MIN KB whose blocks are not cached is cut into CHUNK pieces done by the pool and the caller at once, each into its own place in the buffer |
| `B4S_PKG_FADVISE=sequential\|random` | none | `posix_fadvise` on the package descriptors: the kernel's own read-ahead on them doubled, or off |
| `B4S_PKG_RAM_CACHE_MB=N` | 4 | the decoded-block cache, now 4-way set-associative with least-recently-used replacement; above 4 MB every decoded block is kept, not only partly read ones |
| `B4S_PKG_READAHEAD_KB=N` | 0 | when a file is read in order, the pool decodes its next N KB into the RAM cache (in runs of 8 blocks, one pread each); starts one pool thread if `B4S_PKG_THREADS` is 0 and raises the RAM cache to 16 MB + 4 × N |
| `B4S_PKG_DISK_CACHE=<dir>`, `B4S_PKG_DISK_CACHE_MB=N` | off (launcher: "Cache data game") | decoded blocks kept in app storage; the next load of the same data reads them from there |
| `B4S_PKG_BURST_MBS` | 4 | the read rate (MB/s in 1-s windows) that counts as a loading burst for the `pkgfs load` lines and the disk cache's age |

### Counters (B4S_PKG_STATS)

```
pkgfs stats 5 s: 680 reads, 99.7 MB (143 KB/read) in 15 ms of read calls (6460 MB/s); I/O 19 ms (102.0 MB in 236 preads),
  AES 14 ms (102.0 MB), inflate 3 ms (27 blocks, libdeflate), disk cache read 0 ms; blocks 1524 stored + 27 compressed
  decoded; RAM cache 2191 hits, 7 misses, 10 waits; read-ahead 1544 blocks, 1518 used; disk cache 0 hits, 0 bad, 0 written,
  0 dropped, 0 evicted (0 MB in it); parallel 0 reads, 0 pieces (0 by the pool)
pkgfs load #1: 102.0 MB in 0.99 s (first to last read, 103.3 MB/s), 695 reads; read calls 0.02 s; I/O 0.43 s (104.2 MB in
  241 preads), AES 0.01 s, inflate 0.00 s (29 blocks, libdeflate), disk cache 0.00 s; RAM cache 2241 hits, 7 misses, 11 waits;
  read-ahead 1578 blocks, 1553 used; disk cache 0 hits, 0 written; parallel 0 reads; biggest: rom/ui/title.arc 60.2 MB,
  rom/game_common.arc 19.8 MB, sound/bgm/bgm_system.sspr 16.8 MB
```

(Real lines from the host benchmark's title scene with read-ahead; line breaks added here, each is one line in
game.log.) "read calls" is the time the game's threads spent inside the reader; I/O, AES and inflate are summed over all threads that did the work (with a pool they can exceed the
read calls). A load is a run of 1-s windows with at least 4 MB/s of reads; its wall time is from its first to
its last read. The three biggest files name the scene. Without the stats the 10-s line of 0.1.2 stays as it was.
At start one line says what is on:
`pkgfs: loading: inflate libdeflate; RAM cache 4 MB (partly read blocks); read-ahead 0 KB; 0 decode threads; disk cache off;
kernel advice none; stats …`.

### libdeflate (faster inflate)

- `tools/deps/fetch_deps.sh deflate` (a separate block in the script): libdeflate **v1.25** (ebiggers/libdeflate
  @ `c8c56a2`, MIT, released 2025-10-31; v1.27 is a week old), checked against the SHA-256 of the checked-out
  files (`a1673a9d…`). Part of the default set (`fetch_deps.sh` with no argument).
- `runtime/b4s/pkgfs.cmake` (included from `runtime/CMakeLists.txt` after `b4s_core`) builds only its
  decompression files (deflate/zlib decompress, adler32, crc32, utils, CPU feature detection) and defines
  `B4S_HAVE_LIBDEFLATE`; without the folder the build goes on with zlib only.
- Same bytes as zlib by construction: libdeflate decodes a complete zlib stream exactly; anything it refuses (raw
  data before an alignment gap, a stream longer than the block, a cut stream, a preset dictionary) is handed to
  the old zlib path. At start a made-up block is checked both ways (and a cut stream must be refused), else
  zlib is used. The disk cache's CRC-32 also uses libdeflate's (PMULL/CRC instructions on arm64).
- Host: inflate time per scene 6 → 3 ms, 10 → 5 ms, 5 → 2 ms (2×). The phone's system zlib is Chromium's
  optimized zlib on recent Android, so the gain there may be smaller; the stats lines show it.
- **On by default**: same output by construction, plus the full byte-for-byte check below.

### Decode pool and parallel reads

`B4S_PKG_THREADS=N` starts N threads named `b4s:pkgdec0…` (on the little cores unless told otherwise: the
loads run while the big cores carry the game). They serve two kinds of work: pieces of a big read, and
read-ahead. With the game's ~125 KB reads the "big read" path never triggers in the scene benchmark (parallel 0):
it helps only large single reads (the start's checks, AvPlayer's whole-movie copy). Read-ahead is where the pool
pays off.

### RAM cache and read-ahead

The cache is now sets of 4 entries with least-recently-used replacement (the old one was 64 direct-mapped
slots), sized by `B4S_PKG_RAM_CACHE_MB`. Entries being decoded by the pool belong to that thread; a reader that
needs one waits for it (`waits` in the stats), or, when the pool has not started it yet, decodes it itself and
fills the entry. Read-ahead follows each file: after a read that continues where the last one of that file
ended, the next N KB are queued once less than half of that window is left ahead.

Effect on the slow path (drvfs, see the tables): preads per scene 1,141-1,755 → 209-384, round 1/2:

| Arm | title | menu | battle |
|---|---|---|---|
| old reader | 433 / 517 ms | 420 / 535 ms | 593 / 875 ms |
| libdeflate only | 386 / 634 ms | 532 / 427 ms | 762 / 633 ms |
| read-ahead 2 MB, 1 thread | 328 / 284 ms | 372 / 372 ms | 471 / 616 ms |
| read-ahead 2 MB, 3 threads, RAM 64 MB | **213 / 208 ms** (478-490 MB/s) | **190 / 222 ms** | **274 / 258 ms** (556-591 MB/s) |
| extracted folder (warm) | 464 ms | 295 ms | 437 ms |
| disk cache, 2nd load | **11 ms** | **10 ms** | **16 ms** |

(drvfs round-trips vary by ±30 % between runs; the libdeflate-only arm is within that noise, as expected for an
I/O-bound path.) From memory (CPU only) read-ahead with one thread is slower than the old reader (46 vs 29 ms for
title): the bench's loader asks for the next piece at once, so it waits for the single pool thread. In the game
the loader works on each piece between reads; the `--think` runs below model that.

**With the game's own work between reads** (`--think 10`: the loader spends 10 ms of CPU per MB it read before
asking for more, ~95 % of a load as on the phone), from the files (drvfs), warm round:

| Arm | title (102 MB) | menu (105 MB) | battle (152 MB) | read calls on the loader's thread |
|---|---|---|---|---|
| the loader's own work alone | 973 ms | 1,001 ms | 1,451 ms | - |
| old reader (zlib) | 1,651 ms | 1,657 ms | 2,492 ms | 677 / 679 / 1,040 ms |
| read-ahead 2 MB, 1 thread | 1,017 ms | 1,011 ms | 1,512 ms | 43 / 25 / 60 ms |
| read-ahead 2 MB, 2 threads, RAM 64 MB | 1,021 ms | 1,016 ms | 1,519 ms | 47 / 29 / 67 ms |
| read-ahead 2 MB, 3 threads, RAM 64 MB | 1,007 ms | 1,021 ms | 1,532 ms | 33 / 34 / 79 ms |
| disk cache, 2nd load | 987 ms | 1,005 ms | 1,473 ms | 14 / 14 / 20 ms |
| extracted folder (pread) | 1,545 ms | 1,467 ms | 2,094 ms | (every read waits) |

Read-ahead takes 94-96 % of the read time off the game's thread: the loads come within 1-5 % of the loader's
own work, **38-39 % faster than the old reader and 28-34 % faster than reading the extracted folder** the same way
(the folder's reads are synchronous too). One pool thread is enough here; more threads add nothing on this path.
The first, cold round of the old reader took 5.7 / 2.5 / 3.3 s (the packages not yet in the OS cache).
From memory with the same think time the old reader's read calls are 36-47 ms per scene and read-ahead's 10-20 ms:
the CPU part moves off the game's thread as well.

**Not on by default yet**: it costs RAM (16 MB + 4 × the window: 24 MB for 2 MB, 64 MB in the tested set) and
threads on the little cores, and the phone's gain depends on its I/O path. Turn it on for the phone A/B below.

### Disk cache ("Cache data game")

- Per package `files/pkgcache/L<n>.dat` (sparse: block b at b × 64 KiB) and `L<n>.meta` (a bit, a CRC-32 and a
  last-use epoch per block; header with the package's size, mtime, CRC-32 of its first 64 KiB and of its block
  table). A meta file written for another package, or damaged, drops the whole cache of that package.
- Reads: RAM cache → disk cache (one pread for adjacent cached blocks, each block's CRC-32 checked; a bad one is
  dropped and decoded again) → the package. Decoded blocks go to a 64-block writer queue and a background thread
  (`b4s:pkgfs`) writes them; when the queue is full a block is not cached this time (`dropped`).
- Size: the launcher's limit; above it the least recently used blocks are punched out (`fallocate`
  PUNCH_HOLE; if the file system cannot, the cache is emptied) down to 90 %. The limit is lowered to what fits
  with 1 GB left free on the phone, and writing stops when free space falls under 512 MB.
- The meta file is rewritten (temporary file + rename) after 2 s without reads or every 30 s of loading, and at
  exit; a power cut at worst loses blocks (they fail their CRC-32 and are decoded again).
- Host: the second load of every scene from the cache takes **10-16 ms** instead of 210-870 ms from the
  packages (from memory: 11 ms vs 29-36 ms); the first load costs more CPU (the writer thread: 125 vs 66 ms CPU
  for title) but no more wall time.
- The 30 GB verification below ran with a 512 MB disk cache that kept evicting (462,052 blocks written, 25,225
  CRC-checked hits, 487 MB in it at the end): no mismatch.
- A 200 MB cache under the 360 MB of scenes (`evict` arm): 2,569 blocks punched out in the first round; in the
  second round title came all from the cache (1,559 hits), menu half (960), battle 361, as least-recently-used
  replacement should.
- On the phone the cache lives in `/data/user/0/io.github.dezer04.b4s/files/pkgcache` (internal storage,
  no FUSE), so a cached load skips the package path, AES and inflate.

### Launcher

- `GameCacheSetting.java` (new) and a "Cache data game" group in **Pengaturan › Data game**:
  **Mati / 2 GB / 4 GB / 8 GB**, default Mati. The row shows what the cache takes on the storage (its allocated
  blocks, not the sparse files' length) and the free space; "Hapus Cache Data Game" empties it (not while the
  game runs). Choosing Mati deletes it (when the game still runs, at its next start instead); a changed size
  asks to restart a game still running.
- `GameActivity.openPackages` (read mode only) passes `B4S_PKG_DISK_CACHE` and `_MB`; when the setting is Mati and
  a cache folder is left, it is removed there.
- **Prepare step in read mode:** nothing slow. The tester logs show `prepared in 767 ms` (boot-linked.bin 138 +
  45 + 88 + 95 ms, the index 4.7 MB), and at each start the reader opens the index and CRC-checks 6 sample files
  in 20-33 ms (`pkgfs: the game is read from 2 package(s) … 20 ms`). Extract mode is the slow one (56.6 s on the
  tester's phone for 30 GB).

## Correctness

- `tools/app/pkgtest/pkgfs_test.c` (synthetic packages: raw/zlib blocks, alignment gaps, short last block,
  PKG-entry files, an update over the base, 8 reader threads) passes with zlib, with libdeflate, and with every
  part on (4 pool threads, read-ahead, 1 MB RAM cache, a 1 MB disk cache that evicts, both cache rounds):
  gcc; clang with ASan + UBSan; clang with TSan (no reports after making the disk cache's shared flags atomic);
  and the NDK r28c arm64 build (ARMv8 AES and libdeflate's arm64 path) under qemu-aarch64.
- `tools/app/pkgtest/pkgfs_verify.c`, the real packages against the extracted `F:\PS4\CUSA01159\uroot`, every
  file byte for byte plus the edge reads, with libdeflate, 2 pool threads on any core, read-ahead 1 MB, RAM
  cache 64 MB and a 512 MB disk cache, 4 reader threads: **PASS — 7,885 files, 30.02 GB byte for byte, 378,480
  edge reads, 0 mismatches, 0 files only in the folder** (3,027 s; 26,195 blocks inflated by libdeflate, 302,884
  blocks read ahead of which 301,109 used).

## Host benchmark

```
# once: the index of your own packages (tools/app/pkgtest, JDK 17+; ~45 s on the PC)
ls app/src/main/java/io/github/dezer04/b4s/pkg/*.java app/src/main/java/io/github/dezer04/b4s/boot/*.java    tools/app/pkgtest/PkgTest.java tools/app/pkgtest/io/github/dezer04/b4s/pkg/*.java | grep -v BootFiles > srcs.txt
javac -nowarn -encoding UTF-8 -d classes @srcs.txt
java -cp classes PkgTest index <game.idx> <base.pkg> <update.pkg>
# then on Linux/WSL (packages read in place)
IDX=<game.idx> BASE=<base.pkg> UPDATE=<update.pkg> FOLDER=<extracted game> MODES="mem file" THINK=0 \
  tools/bench/pkgfs_bench.sh [base libdeflate pool readahead ram little all disk evict folder]
```

`pkgfs_bench` also replays a tester's real reads: `pkgfs_bench <idx> <base> <update> - --trace game.log`
(from a run with `B4S_PKG_TRACE=1`), one thread per game thread.

## Phone test plan

The Poco X6 plays from the extracted folder `/sdcard/B4S/CUSA01159` that adb pushed; it has no packages yet.
The update package alone (28 MB) is not enough: the game's data is in the base package (29.9 GB).

**Setup (once).** Copy both packages to the phone (`adb push "[SuperPSX]-…Game-[5.05+]-PS4.pkg"
/sdcard/Download/`, ~30 GB: USB 2.0 ~15 min; or MTP), keep the extracted folder for the A arm. Install
`build/apk/b4s-0.1.3-pkg-android-arm64.apk` over the current app (prefs kept). Launcher: Pilih File Game (base +
update) → Siapkan → **Baca langsung**. The start screen then plays from the packages; to go back to the folder
for arm A, use Data game › Ganti Cara Memuat or clear the chosen files.

**A shortcut without the launcher** (tests the `/sdcard` FUSE path, not the picker's descriptor): push the PC's
`game.idx` to `/sdcard/B4S/pkg/game.idx` and set env.txt `B4S_PKG_INDEX=/sdcard/B4S/pkg/game.idx` and
`B4S_PKG_FDS=/sdcard/Download/<base>.pkg,/sdcard/Download/<update>.pkg` (paths instead of descriptors).

**The reader alone on the phone, no game** (5 minutes, answers "how slow is the phone's package I/O"):
`build/pkgfast/pkgfs_bench_arm64` is the benchmark built with the NDK (static). Push it, `game.idx` and
`tools/bench/pkgfs_scenes.txt` to `/data/local/tmp`, then for each arm
`adb shell 'cd /data/local/tmp && B4S_PKG_THREADS=2 B4S_PKG_READAHEAD_KB=2048 ./pkgfs_bench_arm64 game.idx
/sdcard/Download/<base>.pkg /sdcard/Download/<update>.pkg pkgfs_scenes.txt --repeat 2 --think 40'`
(`--think 40`: ~40 ms of the loader's own work per MB, as the X6's logs show; no env for the old reader;
`--mem` for the CPU cost alone; `--folder /sdcard/B4S/CUSA01159` for the extracted
folder; `B4S_PKG_THREADS_CORES=big` to compare cores). The `RESULT` lines are the phone's version of the tables
above. Drop the page cache between cold runs only if the phone is rooted; otherwise compare warm rounds.

**Arms** (each: force-stop, start, title → menu → Free Battle Osaka via `tools/phone/app_bench.sh <label> 60`,
then back to the menu and the same battle again; env.txt via `tools/phone/app_test.sh env …`; always
`B4S_PKG_STATS=1`):

| Arm | env.txt / launcher | What it answers |
|---|---|---|
| A | extracted folder (no package chosen) | the target: `events.txt` times, "guest file reads" |
| B | packages, defaults (libdeflate) | today's package cost, split (I/O vs AES vs inflate) |
| B2 | B + `B4S_PKG_FADVISE=sequential` | does the kernel's read-ahead on the descriptor help |
| C | B + `B4S_PKG_INFLATE=zlib` | libdeflate's gain on the phone (compare `inflate` per block) |
| D | B + `B4S_PKG_THREADS=2 B4S_PKG_READAHEAD_KB=2048 B4S_PKG_RAM_CACHE_MB=64` | read-ahead on the little cores |
| E | D + `B4S_PKG_THREADS_CORES=big` | the same on the big cores (does it cost battle fps?) |
| F | B + launcher Cache data game **4 GB** | the second load of each scene from the cache; then restart the app and load again |
| G | D + F | everything |
| T | B + `B4S_PKG_TRACE=1`, one run | the real read pattern for `pkgfs_bench --trace` on the PC |

Compare per arm: the `pkgfs load #n` lines (MB, wall s, read calls s, I/O s, preads), `events.txt` step times
of app_bench (start → title → menu → battle), the battle fps (must not drop with D/E/G), and RSS in the
`Memory pressure` lines (D/G add up to 64 MB). If B's I/O share is small and the loads are still slow, the time
is elsewhere (the game's own unpacking or shader work) and the package path is not the cause.

**What a tester should send** (Pengaturan › Lanjutan › Kirim Log): the zip (game.log, game-prev.log, device.txt,
prepare.log), plus where the .pkg files are (internal Download folder or SD card), which arm/env.txt lines were
used, and how long the loads felt. For a trace run, game.log grows by ~100 bytes per read (a few MB per load).

## Builds (not run on a phone)

- libmain.so: `build/pkgfast/libmain.so`, built on rn4qsla (`~/ag/pkgfast`, the shared tree with this delta from
  HEAD 8f9b75d), sha256 `a336442944c91091ed5006a32708fb9fd9ab55310658c815956ba24118d838d8`, md5
  `03d502600a1ccc4eb5ecc86d75b51a1c`.
- APK: `build/apk/b4s-0.1.3-pkg-android-arm64.apk` (0.1.3-pkg, versionCode 42, debug key), sha256
  `C6CA2A064D59B081CC5EED37DA015018D3E7811EF842641AE1AD36411459DB74`.
- `build/pkgfast/pkgfs_bench_arm64`: the benchmark for the phone (NDK r28c, static).

## Files

| File | Change |
|---|---|
| `runtime/b4s/pkgfs.c` | counters, libdeflate path, set-associative RAM cache, decode pool, read-ahead, disk cache, housekeeping thread |
| `runtime/b4s/pkgfs.h` | comment |
| `runtime/b4s/pkgfs.cmake` (new), `runtime/CMakeLists.txt` (one include) | libdeflate's decompression files |
| `tools/deps/fetch_deps.sh` | `deflate` part (own block), in the default set |
| `tools/bench/pkgfs_bench.c`, `pkgfs_bench.sh`, `pkgfs_scenes.txt` (new) | host benchmark (also builds for arm64 with the NDK) |
| `app/.../GameCacheSetting.java` (new), `SettingsPage.java`, `GameActivity.java` | Cache data game |

## Next

1. Phone arms A-G; with D/G faster and battle fps unchanged, make read-ahead (2 threads, 2 MB, RAM 32-64 MB) the
   default for read mode.
2. If the I/O share stays large with read-ahead, look at the picker's descriptor (arm B2 tries the kernel's
   read-ahead; the env.txt shortcut compares a plain `/sdcard` path).
3. Replay a tester's `B4S_PKG_TRACE` log on the PC to tune the window and the RAM size with the game's real order.
