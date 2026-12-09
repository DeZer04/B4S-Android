/* B4S-Android (GPL-2.0-or-later): shader preparation from the player's own files, for the renderer's recipe
 * prebuild (docs/research/shader-offline.md, "Prepare helper"). */
#ifndef B4S_SHADER_PREPARE_H
#define B4S_SHADER_PREPARE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pack every program of the game's shader packages, not only the recipe's (~180 MB instead of a few MB). */
#define B4S_SHADER_PREPARE_ALL 1u
/* Rebuild the pack even when its stamp says nothing changed. */
#define B4S_SHADER_PREPARE_FORCE 2u
/* One scanning thread instead of up to 4: the game runs beside it (B4S, 2026-12-10, ShaderPrepare.java). */
#define B4S_SHADER_PREPARE_ONE_THREAD 4u
/* Bits 16-31: the pack's time budget in seconds (0: none). Past it the scan stops and the pack is left as it was. */
#define B4S_SHADER_PREPARE_BUDGET(seconds) ((unsigned)(seconds) << 16)

/* Writes into out_dir (created if missing):
 *   recipe.zip         the *.meta and *.key files of the player's pipeline cache `cache_dir`
 *                      (files/gpu[-system]/cache/<serial>), stored: the renderer's shader recipe
 *                      (BB_SHADER_RECIPE). Kept as it is when the cache holds none (wiped by a driver change)
 *                      or nothing newer than the zip, or fewer files than the zip (wiped and partly rebuilt).
 *   recipe.programs    the programs the cache has SPIR-V for ("<pgm>_<perm>_v<n>.spv"), one hex hash a line
 *   gcn_shaders.bin    BBGCN002: the GCN code of those programs (or all, B4S_SHADER_PREPARE_ALL) from
 *                      the .arc files of nativePS4/sa/PS4, read through pkgfs when it is active, else under game_root
 *                      (BB_GCN_SHADERS)
 *   gcn_shaders.stamp  the archives' names and sizes and the program list: the pack is rebuilt only when
 *                      they change
 * cache_dir may be NULL (pack only). Returns 0, or -1 with the reason in `summary`; `summary` also gets a
 * one-line report on success. */
int b4s_shader_prepare(const char *game_root, const char *cache_dir, const char *out_dir, unsigned flags,
                       char *summary, size_t summary_size);

#ifdef __cplusplus
}
#endif
#endif
