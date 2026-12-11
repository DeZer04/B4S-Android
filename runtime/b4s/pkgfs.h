/* B4S-Android (GPL-2.0-or-later): the game's files read straight from the player's .pkg files.
 *
 * The launcher (app/.../pkg/PkgIndex.java) parses the packages once and writes an index: each package's
 * keys and PFSC block table, and the merged game folder (the base game with its update laid over it).
 * This reader decodes files from it on demand: AES-XTS (ARMv8 crypto, or a portable fallback) and zlib,
 * a block at a time, with a small cache of decoded blocks. pcport/runtime_file.c serves /app0 from it
 * and AvPlayer reads movies through it. See docs/research/launcher-pkg.md.
 * Loading speed (B4S_PKG_STATS, _INFLATE, _THREADS, _RAM_CACHE_MB, _READAHEAD_KB, _DISK_CACHE): pkgfs.c's
 * header and docs/research/pkg-fast-read.md. */
#ifndef B4S_PKGFS_H
#define B4S_PKGFS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct B4sPkgNode B4sPkgNode;

/* Opens the index (B4S_PKG_INDEX) and the packages: `sources` lists one per index layer, comma-separated,
 * each a file descriptor number (the app's, from the system file picker) or a path. Checks each package's
 * size and the index's sample files (CRC-32). 0, or -1 with the reason printed.
 * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): an index of version 2 may have folder
 * layers, the player's extracted base game or update folder under or over a package; such a layer's source is the
 * folder's absolute path, with ',' written %2C and '%' written %25. */
int b4s_pkgfs_init(const char *index_path, const char *sources);
/* Both from the environment (B4S_PKG_INDEX, B4S_PKG_FDS); 0 when unset, -1 when set and failing. B4S, 2026-12-11: it
 * first prints B4S_GAME_SOURCE (the launcher's one line naming the source layout) for game.log, set or not the index. */
int b4s_pkgfs_init_from_env(void);
int b4s_pkgfs_active(void);

/* B4S, 2026-12-11 (mixed source): whether `node` is a file of a folder layer, and its host path "<folder>/<path>" (the
 * file itself: pcport/runtime_file.c opens it as a host file, as a game folder's). 0 for package files, folders and
 * NULL; 0 also when `out` is too small. */
int b4s_pkgfs_in_folder(const B4sPkgNode *node);
int b4s_pkgfs_host_path(const B4sPkgNode *node, char *out, size_t size);

/* A path inside the game folder ("nativePS4/rom/a.arc", '/' separated, case ignored), or NULL. */
const B4sPkgNode *b4s_pkgfs_lookup(const char *path);
/* A guest path: "/app0/...", "/hostapp/..." or relative (the game folder); NULL for other mounts. */
const B4sPkgNode *b4s_pkgfs_lookup_guest(const char *guest);

int b4s_pkgfs_is_dir(const B4sPkgNode *node);
uint64_t b4s_pkgfs_size(const B4sPkgNode *node);
uint64_t b4s_pkgfs_mtime(const B4sPkgNode *node);
uint32_t b4s_pkgfs_inode(const B4sPkgNode *node);
/* A folder's entries, in name order; NULL at the end (and for files). */
const B4sPkgNode *b4s_pkgfs_first_child(const B4sPkgNode *dir);
const B4sPkgNode *b4s_pkgfs_next_sibling(const B4sPkgNode *node);
/* The entry's own name (not NUL-terminated: `length`). */
const char *b4s_pkgfs_name(const B4sPkgNode *node, size_t *length);

/* Up to `size` bytes at `offset`: the bytes read (0 at the end), or -errno. Thread-safe. */
int64_t b4s_pkgfs_read(const B4sPkgNode *node, void *buffer, uint64_t size, uint64_t offset);

/* For the log: bytes and blocks decoded so far. */
void b4s_pkgfs_report(void);

/* B4S, 2026-12-10: blocks this thread decodes from now on (`on`) stay out of the disk cache (B4S_PKG_DISK_CACHE): a
 * one-time scan of whole packages (b4s/shader_prepare.c) must not push out the blocks the game reads again. */
void b4s_pkgfs_thread_no_store(int on);

#ifdef __cplusplus
}
#endif
#endif
