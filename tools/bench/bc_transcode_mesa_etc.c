// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-08: Mesa's ETC2/EAC decoder (src/mesa/main/texcompress_etc.c, MIT; LunarG and Intel) as a CPU
// decoder for tools/bench/bc_transcode_vk_test.cpp, for devices without ETC2 sampling (lavapipe has none). The
// test script downloads that file at a fixed commit and extracts its block decoders (from struct etc2_block to
// etc2_rgba8_fetch_texel) into mesa_etc_extract.h; nothing of Mesa is kept in this repository.
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef short GLshort;
typedef signed char GLbyte;
typedef unsigned int GLuint;
typedef int GLint;
typedef unsigned char GLboolean;
#define GL_FALSE 0
#define CLAMP(X, MIN, MAX) ((X) < (MIN) ? (MIN) : ((X) > (MAX) ? (MAX) : (X)))
#define MIN2(A, B) ((A) < (B) ? (A) : (B))
#define UNREACHABLE(str) __builtin_unreachable()
#define UNUSED_TEXSTORE_PARAMS void
#define assert(x) ((void)0)

#include "mesa_etc_extract.h"

// kind: 0 EAC R11, 1 EAC R11 signed, 2 EAC RG11, 3 EAC RG11 signed, 4 ETC2 RGB8A1, 5 ETC2 RGBA8.
// out: per texel (4y + x) four values: EAC on the 11-bit scale (0..2047, -1023..1023), ETC2 RGBA8.
void mesa_etc_decode(int kind, const uint8_t* src, int32_t out[16][4]) {
    struct etc2_block block;
    memset(out, 0, sizeof(int32_t) * 64);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            int32_t* texel = out[4 * y + x];
            if (kind <= 3) {
                const int channels = kind >= 2 ? 2 : 1;
                const bool is_signed = kind & 1;
                for (int c = 0; c < channels; ++c) {
                    etc2_r11_parse_block(&block, src + 8 * c);
                    if (is_signed) {
                        int16_t v;
                        etc2_signed_r11_fetch_texel(&block, x, y, (uint8_t*)&v);
                        texel[c] = v >= 0 ? (v >> 5) : -((-v) >> 5);
                    } else {
                        uint16_t v;
                        etc2_r11_fetch_texel(&block, x, y, (uint8_t*)&v);
                        texel[c] = v >> 5;
                    }
                }
            } else {
                uint8_t rgba[4] = {0, 0, 0, 255};
                if (kind == 4) {
                    etc2_rgb8_parse_block(&block, src, true);
                    etc2_rgb8_fetch_texel(&block, x, y, rgba, true);
                } else {
                    etc2_rgba8_parse_block(&block, src);
                    etc2_rgba8_fetch_texel(&block, x, y, rgba);
                }
                for (int c = 0; c < 4; ++c) {
                    texel[c] = rgba[c];
                }
            }
        }
    }
}
