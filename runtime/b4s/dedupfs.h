/* B4S-Android (GPL-2.0-or-later): a deduplicated game folder (B4S Lite stage 2,
 * docs/research/lite-edition-2026-12-09.md C8).
 *
 * The many .arc files of the game carry the same entries over and over (every mission archive has its own copy of
 * shared stage and character data). A dev tool rewrites a game folder so that each distinct piece is stored once:
 * files with shared pieces are removed from the folder and described in <game>/b4s-dedup/index.b4sd as a list of
 * segments, each a byte range of a pack file (<game>/b4s-dedup/pack-NNN.b4sp). Every other file stays as it was.
 * pcport/runtime_file.c serves the removed files from here (open, stat, read, pread, seek, directory listings), byte
 * for byte the original. B4S_DEDUP=auto (default) uses the index when there is one, =off ignores it, =shared reads
 * through one descriptor per pack for all files instead of each open file opening the packs it reads.
 *
 * Format (little-endian; the dev tool writes it, tools/app/deduptest checks it against the original files):
 *   index.b4sd   header (96 bytes): "B4SDEDUP", u32 version 1, u32 header size 96, u32 files, u32 packs,
 *                u32 segments, u32 names size, u8 set id[16], u64 bytes of all files, u64 bytes in the packs,
 *                u32 CRC-32 of the whole index with this field 0, 28 bytes 0;
 *                then 8-byte aligned: u64 size per pack; files (24 bytes: u32 name offset, u32 name length,
 *                u64 size, u32 first segment, u32 segments), sorted by path with A-Z folded to a-z; segments
 *                (16 bytes: u32 offset in the file, u32 length, u64 offset in the pack | pack << 48), in file order
 *                and gap-free; a SHA-256 of each original file; the paths ('/' separated, relative to the game
 *                folder, ASCII).
 *   pack-NNN.b4sp  header (64 bytes): "B4SDPACK", u32 version 1, u32 pack number, u8 set id[16], u64 data
 *                bytes, 24 bytes 0; then the data. */
#ifndef B4S_DEDUPFS_H
#define B4S_DEDUPFS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct B4sDedupFile B4sDedupFile;

/* Loads <root>/b4s-dedup/index.b4sd and opens its packs (checks the index's CRC-32, its tables, each pack's size,
 * header and set id). 1 = active, 0 = no index there or B4S_DEDUP=off, -1 = an index that cannot be used (the reason
 * is printed; its files are then missing). A second call replaces the first (not while files are being read). */
int b4s_dedup_init(const char *root);
int b4s_dedup_active(void);
/* Closes the packs and forgets the index (host tests). */
void b4s_dedup_shutdown(void);

/* A file of the index: `path` relative to the game folder ("nativePS4/rom/a.arc"; case, a leading '/', doubled '/'
 * and "." components ignored), or NULL. */
const B4sDedupFile *b4s_dedup_lookup(const char *path);
uint64_t b4s_dedup_size(const B4sDedupFile *file);
uint32_t b4s_dedup_inode(const B4sDedupFile *file);
/* For stat: the index file's modification time (seconds), its mode and block size (a file of the same folder). */
int64_t b4s_dedup_mtime(void);
void b4s_dedup_stat_like(uint32_t *mode, uint32_t *blksize);
/* The path as stored (not NUL-terminated: `length`). */
const char *b4s_dedup_path(const B4sDedupFile *file, size_t *length);
/* The original file's SHA-256 as recorded by the tool (32 bytes). */
const uint8_t *b4s_dedup_sha256(const B4sDedupFile *file);
/* All files, in index order (tests). */
size_t b4s_dedup_count(void);
const B4sDedupFile *b4s_dedup_at(size_t index);

/* Pack descriptors of one open file: a read opens the packs it needs on first use (B4S_DEDUP=auto), so each open
 * file keeps its own kernel read-ahead as the original file did. NULL = the shared descriptors (B4S_DEDUP=shared, or
 * out of memory). b4s_dedup_fds_close closes them; both are thread-safe per descriptor set. */
typedef struct B4sDedupFds B4sDedupFds;
B4sDedupFds *b4s_dedup_fds_open(void);
void b4s_dedup_fds_close(B4sDedupFds *fds);

/* Up to `size` bytes at `offset`: the bytes read (0 at or past the end, fewer only at the end), or -errno (-EFAULT:
 * the buffer faulted in the kernel's copy; nothing is left half-done that a retry would not redo). Thread-safe. */
int64_t b4s_dedup_read(const B4sDedupFile *file, B4sDedupFds *fds, void *buffer, uint64_t size, uint64_t offset);

/* The files of the index directly inside folder `dir` (relative to the game folder; "" = the game folder): calls
 * `add(ctx, name, length)` with each name (not NUL-terminated), in index order. The count. */
size_t b4s_dedup_list(const char *dir, void (*add)(void *ctx, const char *name, size_t length), void *ctx);

/* For the log: files opened and read through the index, bytes, segments, pack opens. */
void b4s_dedup_report(void);

#ifdef __cplusplus
}
#endif
#endif
