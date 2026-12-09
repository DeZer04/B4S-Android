/* B4S, 2026-12-09 (agent WIDEMENU, docs/research/widescreen-2026-12-08.md section 14): runs cGUI's anchor points
 * function 0xaec2d0 natively on an x86-64 Linux host, the original v1.02 bytes against the bytes of a patch file with
 * --gui-center (tools/bbprobe/make_patches.py; the "Layar lebar" layer), on fake GUI units and screen rects. Each copy
 * of the eboot image (make_patches.eboot_image, the player's own dump, never in git) is mapped whole, so the rip-relative
 * loads (the original's 0.5 and jump table, the patch's two vtables) find their targets. Checked: every anchor point of
 * the patched function equals the original's bit for bit, except LeftTop's x, which is L + max(0, (W - H * w / h) / 2)
 * (w x h the unit's reference size at rGUI +0x80/+0x84); and LeftTop stays at the left edge for the units the patch
 * leaves out (uGUIHud, uGUICannonGauge), without a reference size, and at 16:9 or narrower.
 *
 *     cc -O1 -ffp-contract=off -o gui_center_test tools/bbprobe/gui_center_test.c
 *     ./gui_center_test image.bin patches-wide.bin
 *
 * Exit status 0 when every case passes. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#if !defined(__x86_64__) || !defined(__linux__)
#error "x86-64 Linux only (the function is x86-64 code with the SysV calling convention)"
#endif

#define PATCH_BASE 0x400000u
#define IMAGE_SIZE 0x1540000u
#define ANCHORS_AT 0xaec2d0u
#define ANCHORS 10 /* cGUI +0x1d0 + 8 * k, k = 0 (none) .. 9 */
static const uint64_t keep_vtables[] = {0x135b3b0 /* uGUIHud */, 0x1356030 /* uGUICannonGauge */};

typedef void (*anchors_fn)(void *unit, const int32_t *rect);

static unsigned char *load_image(const char *path) {
    unsigned char *m = mmap(NULL, IMAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    FILE *f = fopen(path, "rb");
    if (m == MAP_FAILED || !f) {
        perror(path);
        exit(2);
    }
    size_t n = fread(m, 1, IMAGE_SIZE, f);
    fclose(f);
    if (n < ANCHORS_AT + 0x200) {
        fprintf(stderr, "%s: %zu bytes, not an eboot image\n", path, n);
        exit(2);
    }
    return m;
}

static int apply_patches(unsigned char *image, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        exit(2);
    }
    unsigned char head[24];
    uint64_t base, count;
    int touched = 0;
    if (fread(head, 1, 24, f) != 24 || (memcmp(head, "G3PATCH2", 8) && memcmp(head, "BBPATCH2", 8))) {
        fprintf(stderr, "%s: not a patch file\n", path);
        exit(2);
    }
    memcpy(&base, head + 8, 8);
    memcpy(&count, head + 16, 8);
    if (base != PATCH_BASE) {
        fprintf(stderr, "%s: base %#llx\n", path, (unsigned long long)base);
        exit(2);
    }
    for (uint64_t k = 0; k < count; k++) {
        uint64_t off, n;
        if (fread(&off, 8, 1, f) != 1 || fread(&n, 8, 1, f) != 1 || off + n > IMAGE_SIZE || n > 4096 ||
            fread(image + off, 1, n, f) != n) {
            fprintf(stderr, "%s: bad write %llu\n", path, (unsigned long long)k);
            exit(2);
        }
        touched |= off <= ANCHORS_AT && ANCHORS_AT < off + n;
    }
    fclose(f);
    return touched;
}

struct unit {
    uint64_t vtable;
    unsigned char pad[0x100 - 8];
    unsigned char *rgui;     /* +0x100 */
    unsigned char rest[0x400];
};

static int failures, cases;

static void run(anchors_fn fn, uint64_t vtable, unsigned char *rgui, const int32_t *rect, float out[2 * ANCHORS]) {
    struct unit *u = calloc(1, sizeof *u);
    memset((unsigned char *)u + 0x1d0, 0xa5, 8 * ANCHORS); /* every point must be written */
    u->vtable = vtable;
    u->rgui = rgui;
    fn(u, rect);
    memcpy(out, (unsigned char *)u + 0x1d0, sizeof(float) * 2 * ANCHORS);
    free(u);
}

static void check(unsigned char *orig, unsigned char *patched, uint64_t vtable, int ref_w, int ref_h, int32_t l, int32_t t,
                  int32_t r, int32_t b, int expect_shift, const char *what) {
    unsigned char rgui[0x100] = {0};
    memcpy(rgui + 0x80, &ref_w, 4);
    memcpy(rgui + 0x84, &ref_h, 4);
    const int32_t rect[4] = {l, t, r, b};
    float a[2 * ANCHORS], p[2 * ANCHORS];
    run((anchors_fn)(orig + ANCHORS_AT), vtable, ref_w ? rgui : NULL, rect, a);
    run((anchors_fn)(patched + ANCHORS_AT), vtable, ref_w ? rgui : NULL, rect, p);
    volatile float dx = 0.0f;
    if (expect_shift) {
        volatile float aspect = (float)ref_w / (float)ref_h;
        volatile float span = aspect * (float)(b - t);
        volatile float half = ((float)(r - l) - span) * 0.5f;
        dx = half > 0.0f ? half : 0.0f;
    }
    volatile float lt = a[2] + dx;
    int ok = 1;
    for (int k = 0; k < 2 * ANCHORS; k++) {
        float want = k == 2 ? lt : a[k];
        if (memcmp(&want, &p[k], 4)) {
            ok = 0;
            printf("  %s: anchor %d %c: patched %.6f, want %.6f (original %.6f)\n", what, k / 2, k % 2 ? 'y' : 'x', p[k],
                   want, a[k]);
        }
    }
    cases++;
    failures += !ok;
    printf("%s %s: rect %d,%d..%d,%d, reference %dx%d: LeftTop x %.3f -> %.3f\n", ok ? "ok  " : "FAIL", what, l, t, r, b,
           ref_w, ref_h, a[2], p[2]);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <eboot image dump> <patch file with --gui-center>\n", argv[0]);
        return 2;
    }
    unsigned char *orig = load_image(argv[1]), *patched = load_image(argv[1]);
    if (!apply_patches(patched, argv[2])) {
        fprintf(stderr, "%s: no write at %#x (not a --gui-center file)\n", argv[2], ANCHORS_AT);
        return 2;
    }
    const uint64_t other = 0x1356020u + 0x5000u; /* any other unit class */
    uint64_t hud = (uint64_t)(uintptr_t)patched + keep_vtables[0], cannon = (uint64_t)(uintptr_t)patched + keep_vtables[1];
    /* the original ignores the vtable; the patched copy compares it with its own image's addresses */
    check(orig, patched, other, 1920, 1080, 0, 0, 1060, 480, 1, "menu unit, 1060x480 (Poco X6, Ringan)");
    check(orig, patched, other, 1920, 1080, 0, 0, 1200, 540, 1, "menu unit, 1200x540");
    check(orig, patched, other, 1920, 1080, 0, 0, 1560, 720, 1, "menu unit, 1560x720");
    check(orig, patched, other, 1920, 1080, 0, 0, 800, 360, 1, "menu unit, 800x360");
    check(orig, patched, other, 1920, 1080, 0, 0, 860, 480, 1, "menu unit, 860x480 (Ringan's own size)");
    check(orig, patched, other, 1920, 1080, 10, 20, 1070, 500, 1, "menu unit, offset rect");
    check(orig, patched, other, 1280, 720, 0, 0, 1060, 480, 1, "menu unit, 1280x720 reference");
    check(orig, patched, other, 1920, 1080, 0, 0, 1920, 1080, 1, "menu unit, 1920x1080 (16:9: no shift)");
    check(orig, patched, other, 1920, 1080, 0, 0, 1024, 768, 1, "menu unit, 4:3 (narrower: no shift)");
    check(orig, patched, other, 0, 0, 0, 0, 1060, 480, 0, "menu unit without a reference size");
    check(orig, patched, hud, 1920, 1080, 0, 0, 1060, 480, 0, "uGUIHud, 1060x480 (kept at the edge)");
    check(orig, patched, cannon, 1920, 1080, 0, 0, 1060, 480, 0, "uGUICannonGauge, 1060x480 (kept at the edge)");
    printf("%d of %d cases passed\n", cases - failures, cases);
    return failures ? 1 : 0;
}
