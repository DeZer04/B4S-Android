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
#ifndef B4S_NO_PKGFS
/* Same, reading b4s-dedup/index.b4sd and b4s-dedup/pack-NNN.b4sp from the active .pkg reader (b4s/pkgfs.c) so
 * deduplicated .pkg files play in direct-read mode without unpacking. 1 = active, 0 = no index in .pkg or
 * B4S_DEDUP=off or pkgfs inactive, -1 = damaged/incomplete index or pack inside .pkg. */
int b4s_dedup_init_pkgfs(void);
#endif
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

/* B4S, 2026-12-09 (docs/research/lite-white-screen-2026-12-09.md): diagnostics for a phone, both off by default (read by
 * b4s_dedup_init; any value but empty, 0 or off turns one on).
 *   B4S_DEDUP_LOG=1     at start: the descriptor limit, the index file's mode, block size and time, and how many folders
 *                       of the index the game folder lacks (an unpacker that leaves out empty folders). Then a line for
 *                       each open and close of a file of the index (what that descriptor read), every failed read and
 *                       every read that returns fewer bytes than asked (offset, asked, got, errno), protected-buffer
 *                       retries, pack opens (each failure, the first 8), a close while a read of that file is under way,
 *                       each folder listing (entries from the game folder and from the index), each stat, access or open
 *                       that misses a folder of the index, and the movie files' fstat and stat (pcport/runtime_file.c);
 *                       and a summary every 10 s (the app may be killed instead of exiting) and at exit: files open,
 *                       reads, MB, time per
 *                       read and the slowest, short and failed reads, reads under way and the oldest of them (a read
 *                       that never returns), pack descriptors open, the process's descriptors against its limit, the
 *                       game's last four opens (any file).
 *   B4S_DEDUP_VERIFY=1  the first open of each file of the index reads the whole file again (a second reader that walks
 *                       the segments without the search) and checks it against the SHA-256 in the index; and every read
 *                       the game makes of a file of the index is read again that way and compared with the bytes in
 *                       the game's buffer. A mismatch names the file, the first differing offset and its segment. Slow
 *                       (each file read twice, once more whole): for a diagnostic run only.
 *   B4S_DEDUP_DELAY_US=<us>  (0 = off, at most 100000) each open, stat and access check of a file of the index waits
 *                       that long first, as a plain file's open on the phone's /sdcard does (the index answers them
 *                       at once): an A/B for a race in the game that instant opens would set off.
 * A host path asked for a file of the index (runtime_file_translate: the movie player) is logged in any case. */
int b4s_dedup_log_on(void);
int b4s_dedup_verify_on(void);
void b4s_dedup_delay(void);
/* pcport/runtime_file.c: a file of the index opened as guest descriptor `fd` (B4S_DEDUP_VERIFY checks it here, once), and
 * closed after `reads` reads of `bytes` bytes, the furthest up to byte `end`. */
void b4s_dedup_opened(const B4sDedupFile *file, const char *guest, int fd);
void b4s_dedup_closed(const B4sDedupFile *file, const char *guest, int fd, uint64_t reads, uint64_t bytes, uint64_t end);
/* B4S_DEDUP_VERIFY: the `size` bytes at `offset` the game was served (`served`, its buffer) against a second reading;
 * 1 (and a log line) when they differ. */
int b4s_dedup_check_read(const B4sDedupFile *file, const void *served, uint64_t size, uint64_t offset);
/* Some file of the index lies below folder `dir` (relative to the game folder). */
int b4s_dedup_is_folder(const char *dir);
/* B4S_DEDUP_LOG: `how` (stat, access, open) of `guest`, a folder of the index, found nothing in the game folder. */
void b4s_dedup_folder_missing(const char *guest, const char *how);
/* B4S_DEDUP_LOG: a read() on guest descriptor `fd` began while another read() of it was under way. */
void b4s_dedup_position_race(const char *guest, int fd);
/* B4S_DEDUP_LOG: the game listed folder `guest`: `in_folder` entries from the game folder, `added` from the index. */
void b4s_dedup_listed(const char *guest, size_t in_folder, size_t added);
/* A reader of host paths asked for `guest`, a file of the index (logged, the first 16). */
void b4s_dedup_host_path(const char *guest);
/* The diagnostics' summary now (`when` names the moment in the line). */
void b4s_dedup_summary(const char *when);
/* Where the summary gets the game's last opens (pcport/runtime_file.c's runtime_file_last_opened). */
void b4s_dedup_last_opens(void (*describe)(char *out, size_t size));

#ifdef __cplusplus
}
#endif
#endif
