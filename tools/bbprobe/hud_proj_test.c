/* B4S, 2026-12-11 (agent SPLITGAUGE, docs/research/splitscreen-gauges-2026-12-11.md): runs the world-to-HUD projection
 * 0x1d8bc0 (enemy gauges and names over their owners) natively on an x86-64 Linux host with the bytes of a patch file
 * (tools/bbprobe/make_patches.py), on a fake sCamera, and checks where cGUI then draws the point inside the viewport:
 * the projection returns it in a design space over the viewport (no viewport offset), and the gauge layouts' roots
 * (ResolutionAdjust 3) are scaled by the viewport's region / 1920x1080, per axis with krixsan's unclamp ("axis", the 16:9
 * presets) or min(sx, sy) with --gui-uniform ("uniform", the "Layar lebar" layer). A case passes when the drawn point is
 * the point's own place in the viewport, Wv * (x + 1) / 2, Hv * (1 - y) / 2 (within 0.01 px).
 * The eboot image (make_patches.eboot_image, the player's own dump, never in git) is mapped whole, so the rip-relative
 * loads find their constants; the stack guard slot 0x13fc300 and sCamera's singleton 0x1521a90 are pointed at the test's
 * own data. The viewport has no camera (+0x38 null), so the function multiplies the stored view and projection matrices
 * (+0xd0, +0x110), set to the identity here: the world point (x, y, z) is its own clip position, w = 1.
 *
 *     cc -O1 -ffp-contract=off -o hud_proj_test tools/bbprobe/hud_proj_test.c
 *     ./hud_proj_test image.bin patches.bin uniform|axis [WxH ...]
 *
 * Without sizes: 1060x480 1200x540 800x360 1600x720 620x280 960x540 860x480 640x360. Each size is checked full screen,
 * as the two 2-player halves (sCamera mMode 2/3), the left and right halves and a quarter; then an empty region must give a
 * finite point. Exit status 0 when every case passes (the "Layar lebar" layer of 1.1.1 fails the 2-player halves, x at
 * half, and the left and right halves). */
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
#define PROJ_AT 0x1d8bc0u
#define GUARD_SLOT 0x13fc300u  /* pointer to the stack guard */
#define SCAMERA 0x1521a90u     /* sCamera singleton pointer */
#define VIEWPORT 0x1a0u        /* viewport stride; the fields below are from sCamera + vp * 0x1a0 */
#define VP_REGION 0x58u        /* l, t, r, b (int32) */
#define VP_CAMERA 0x38u        /* uCamera *, null: stored matrices */
#define VP_VIEW 0xd0u          /* 4 x 4 floats */
#define VP_PROJ 0x110u         /* 4 x 4 floats */

typedef void (*proj_fn)(float *out, void *unused, const float *pos, uint32_t viewport);

static uint64_t guard = 0x5a5aa5a5c3c33c3cull;
static unsigned char scamera[0x40 + 8 * VIEWPORT];

static unsigned char *load_image(const char *path) {
    unsigned char *m = mmap(NULL, IMAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    FILE *f = fopen(path, "rb");
    if (m == MAP_FAILED || !f) {
        perror(path);
        exit(2);
    }
    size_t n = fread(m, 1, IMAGE_SIZE, f);
    fclose(f);
    if (n < GUARD_SLOT + 8) {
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
        touched |= off < PROJ_AT + 0x400 && PROJ_AT <= off + n;
    }
    fclose(f);
    return touched;
}

static void identity(unsigned char *at) {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    memcpy(at, m, sizeof m);
}

static int failures, cases, uniform;

/* One viewport (region l, t, r, b) of a w x h screen; the world points are their own NDC. */
static void check(proj_fn fn, const char *what, int32_t l, int32_t t, int32_t r, int32_t b) {
    static const float points[][2] = {{0, 0}, {0.5f, -0.5f}, {-0.9f, 0.9f}, {0.9f, -0.9f}};
    const uint32_t vp = 1; /* any of the eight */
    unsigned char *v = scamera + vp * VIEWPORT;
    const int32_t region[4] = {l, t, r, b};
    memset(scamera, 0, sizeof scamera);
    memcpy(v + VP_REGION, region, sizeof region);
    identity(v + VP_VIEW);
    identity(v + VP_PROJ);
    const float wv = (float)(r - l), hv = (float)(b - t);
    const float sx = wv / 1920.0f, sy = hv / 1080.0f; /* cGUI 0xaea8e8..0xaea8fd: rect / the layout's 1920x1080 */
    const float gx = uniform ? (sx < sy ? sx : sy) : sx, gy = uniform ? (sx < sy ? sx : sy) : sy;
    int ok = 1;
    float first[2] = {0, 0};
    char detail[1024] = "";
    for (size_t k = 0; k < sizeof points / sizeof *points; k++) {
        const float pos[4] = {points[k][0], points[k][1], 0.5f, 1.0f};
        float out[4] __attribute__((aligned(16))) = {-1, -1, -1, -1};
        fn(out, NULL, pos, vp);
        const float px = gx * out[0], py = gy * out[1];
        const float want_x = wv * (points[k][0] + 1.0f) * 0.5f, want_y = hv * (1.0f - points[k][1]) * 0.5f;
        if (!k) {
            first[0] = px;
            first[1] = py;
        }
        if (!(px - want_x < 0.01f && want_x - px < 0.01f && py - want_y < 0.01f && want_y - py < 0.01f)) {
            ok = 0;
            const size_t used = strlen(detail);
            snprintf(detail + used, sizeof detail - used,
                     "    point (%.2f, %.2f): drawn at (%.2f, %.2f) in the viewport, want (%.2f, %.2f); design (%.2f, %.2f)\n",
                     points[k][0], points[k][1], px, py, want_x, want_y, out[0], out[1]);
        }
    }
    cases++;
    failures += !ok;
    printf("%s %-34s region %4d,%4d..%4d,%4d: centre drawn at (%.2f, %.2f), want (%.2f, %.2f)\n", ok ? "ok  " : "FAIL", what,
           l, t, r, b, first[0], first[1], wv * 0.5f, hv * 0.5f);
    fputs(detail, stdout);
}

/* An empty region (a viewport not in use) must give a finite point (the game's own clamp gives 0, krixsan's 1920-wide
 * values; a division by a zero scale would give NaN). */
static void check_empty(proj_fn fn) {
    const uint32_t vp = 1;
    unsigned char *v = scamera + vp * VIEWPORT;
    memset(scamera, 0, sizeof scamera);
    identity(v + VP_VIEW);
    identity(v + VP_PROJ);
    const float pos[4] = {0.5f, -0.5f, 0.5f, 1.0f};
    float out[4] __attribute__((aligned(16))) = {-1, -1, -1, -1};
    fn(out, NULL, pos, vp);
    const int ok = out[0] - out[0] == 0.0f && out[1] - out[1] == 0.0f; /* false for NaN and infinities */
    cases++;
    failures += !ok;
    printf("%s empty region 0,0..0,0: design point (%g, %g)\n", ok ? "ok  " : "FAIL", out[0], out[1]);
}

int main(int argc, char **argv) {
    if (argc < 4 || (strcmp(argv[3], "uniform") && strcmp(argv[3], "axis"))) {
        fprintf(stderr, "usage: %s <eboot image dump> <patches.bin> uniform|axis [WxH ...]\n", argv[0]);
        return 2;
    }
    unsigned char *image = load_image(argv[1]);
    if (!apply_patches(image, argv[2]))
        fprintf(stderr, "%s: no write in the projection 0x1d8bc0 (the game's own clamp)\n", argv[2]);
    uniform = !strcmp(argv[3], "uniform");
    const uint64_t guard_at = (uint64_t)(uintptr_t)&guard, scamera_at = (uint64_t)(uintptr_t)scamera;
    memcpy(image + GUARD_SLOT, &guard_at, 8);
    memcpy(image + SCAMERA, &scamera_at, 8);
    proj_fn fn = (proj_fn)(image + PROJ_AT);
    static const char *defaults[] = {"1060x480", "1200x540", "800x360", "1600x720", "620x280", "960x540", "860x480",
                                     "640x360"};
    const int n = argc > 4 ? argc - 4 : (int)(sizeof defaults / sizeof *defaults);
    for (int i = 0; i < n; i++) {
        const char *size = argc > 4 ? argv[4 + i] : defaults[i];
        int w, h;
        if (sscanf(size, "%dx%d", &w, &h) != 2) {
            fprintf(stderr, "%s: not WxH\n", size);
            return 2;
        }
        printf("%s, %s GUI scale:\n", size, uniform ? "uniform" : "per-axis");
        /* sCamera 0xd90990: mMode 0 the render size, 2/3 top/bottom half (2 players), 4/5 left/right, 6 a quarter */
        check(fn, "full screen", 0, 0, w, h);
        check(fn, "2 players, top half (mMode 2)", 0, 0, w, h / 2);
        check(fn, "2 players, bottom half (mMode 3)", 0, h / 2, w, h);
        check(fn, "left half (mMode 4)", 0, 0, w / 2, h);
        check(fn, "right half (mMode 5)", w / 2, 0, w, h);
        check(fn, "quarter (mMode 6)", 0, 0, w / 2, h / 2);
    }
    check_empty(fn);
    printf("%d of %d cases passed\n", cases - failures, cases);
    return failures ? 1 : 0;
}
