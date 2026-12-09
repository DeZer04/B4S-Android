/* B4S, 2026-12-09 ("HUD minimal", docs/research/lite-edition-2026-12-09.md part A): runs the stubs of
 * patches-litehud.bin (tools/bbprobe/make_patches.py --lite-hud) natively on an x86-64 Linux host, on fake GUI units,
 * for every value of the flag byte: the cave goes to its image offset in a fake image, the class draw at 0x1d77f0 is a
 * jump to fake_draw below (which records what the draw saw), and the four draw slots' values (at the patches' base)
 * give the stubs. Checked: which units are drawn; which instances lose Visible (bit 0 of +0x54) during the draw, and
 * only those the flag names that are visible, in range and present; every bit set back after it, and no other bit
 * touched; the draw's arguments and return value; callee-saved registers; a 16-byte aligned stack at the draw.
 *
 *     cc -O1 -o lite_hud_cave_test tools/bbprobe/lite_hud_cave_test.c
 *     ./lite_hud_cave_test app/src/main/assets/boot/patches-litehud.bin
 *
 * Exit status 0 when every case passes. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#if !defined(__x86_64__) || !defined(__linux__)
#error "x86-64 Linux only (the cave is x86-64 code with the SysV calling convention)"
#endif

#define PATCH_BASE 0x400000u
#define IMAGE_SIZE 0x1540000u
#define FLAG_AT 0x153df08u
#define DRAW_AT 0x1d77f0u
#define CAVE_LO 0x10640e0u
#define CAVE_HI 0x1064220u
enum { HUD, GUIDE, PLINFO, GATE, CLASSES };
static const uint64_t vtables[CLASSES] = {0x135b3b0, 0x135aae0, 0x1362330, 0x135a8d0};
static const char *const class_names[CLASSES] = {"uGUIHud", "uGUIGuide", "uGUIPlInfo", "uGUIGate"};
/* what each class hides with each bit (make_patches.py LITE_HUD_UNITS): instance indexes, or the whole unit */
static const int hud_dialog[] = {37};
static const int guide_notice[] = {3, 5, 6, 9, 10, 11, 12, 14, 15};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static unsigned char *image;
static uint64_t stubs[CLASSES];

/* a GUI unit as the cave reads it: +0x100 the rGUI (whose +0x70 is its file header, +0x44 there the instance count),
 * +0x110 the instance table; an instance's flags at +0x54 */
#define INSTANCES 96
struct fake {
    unsigned char unit[0x300];
    unsigned char rgui[0x80];
    unsigned char header[0x80];
    void *table[INSTANCES];
    unsigned char inst[INSTANCES][0x60];
};

static struct {
    int calls;
    void *unit, *ctx;
    uint32_t flags[INSTANCES];
    int aligned;
} seen;
static struct fake *current;
#define DRAW_RESULT 0x5eedf00dcafe1234ull

__attribute__((noinline)) uint64_t fake_draw(void *unit, void *ctx) {
    __attribute__((aligned(16))) volatile unsigned char probe[16];
    seen.aligned = ((uintptr_t)probe & 15) == 0; /* the compiler places it assuming an ABI-aligned stack */
    seen.calls++;
    seen.unit = unit;
    seen.ctx = ctx;
    for (int i = 0; i < INSTANCES; ++i) memcpy(&seen.flags[i], current->inst[i] + 0x54, 4);
    probe[0] = 0;
    return DRAW_RESULT;
}

/* call fn(unit, ctx) with known values in the callee-saved registers; out[0..5] = rbx, rbp, r12..r15 after it */
uint64_t call_checked(uint64_t fn, void *unit, void *ctx, uint64_t *out);
__asm__(".text\n.globl call_checked\ncall_checked:\n"
        "push %rbx\npush %rbp\npush %r12\npush %r13\npush %r14\npush %r15\n"
        "push %rcx\n"                          /* out; 7 pushes after the return address: rsp 16-byte aligned */
        "mov %rdi, %rax\nmov %rsi, %rdi\nmov %rdx, %rsi\n"
        "movabs $0x1111111111111111, %rbx\nmovabs $0x2222222222222222, %rbp\n"
        "movabs $0x3333333333333333, %r12\nmovabs $0x4444444444444444, %r13\n"
        "movabs $0x5555555555555555, %r14\nmovabs $0x6666666666666666, %r15\n"
        "call *%rax\n"
        "pop %rcx\n"
        "mov %rbx, 0(%rcx)\nmov %rbp, 8(%rcx)\nmov %r12, 16(%rcx)\n"
        "mov %r13, 24(%rcx)\nmov %r14, 32(%rcx)\nmov %r15, 40(%rcx)\n"
        "pop %r15\npop %r14\npop %r13\npop %r12\npop %rbp\npop %rbx\nret\n");

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; printf("  FAIL " __VA_ARGS__); printf("\n"); } } while (0)

static void load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    char magic[8];
    uint64_t head[2];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "G3PATCH2", 8) || fread(head, 8, 2, f) != 2 ||
        head[0] != PATCH_BASE) {
        fprintf(stderr, "%s: not a G3PATCH2 file at base 0x%x\n", path, PATCH_BASE);
        exit(2);
    }
    int cave = 0, slots = 0;
    for (uint64_t k = 0; k < head[1]; ++k) {
        uint64_t w[2];
        unsigned char data[4096];
        if (fread(w, 8, 2, f) != 2 || !w[1] || w[1] > sizeof data || fread(data, 1, w[1], f) != w[1]) {
            fprintf(stderr, "%s: bad entry\n", path);
            exit(2);
        }
        if (w[0] >= CAVE_LO && w[0] + w[1] <= CAVE_HI) {
            memcpy(image + w[0], data, w[1]);
            ++cave;
            continue;
        }
        for (int c = 0; c < CLASSES; ++c) {
            if (w[0] == vtables[c] + 0x60 && w[1] == 8) {
                uint64_t v;
                memcpy(&v, data, 8);
                if (v < PATCH_BASE + CAVE_LO || v >= PATCH_BASE + CAVE_HI) {
                    fprintf(stderr, "%s slot: 0x%llx is not a stub\n", class_names[c], (unsigned long long)v);
                    exit(2);
                }
                stubs[c] = (uint64_t)(uintptr_t)image + (v - PATCH_BASE); /* rebased, as the loader does */
                ++slots;
            }
        }
    }
    fclose(f);
    if (cave != 1 || slots != CLASSES) {
        fprintf(stderr, "%s: %d cave writes, %d of %d draw slots\n", path, cave, slots, CLASSES);
        exit(2);
    }
}

static void setup(struct fake *u, uint32_t count, int with_table, int with_rgui) {
    memset(u, 0, sizeof *u);
    void *p = with_rgui ? u->rgui : NULL;
    memcpy(u->unit + 0x100, &p, 8);
    p = with_table ? (void *)u->table : NULL;
    memcpy(u->unit + 0x110, &p, 8);
    p = u->header;
    memcpy(u->rgui + 0x70, &p, 8);
    memcpy(u->header + 0x44, &count, 4);
    for (int i = 0; i < INSTANCES; ++i) {
        u->table[i] = u->inst[i];
        /* a mix: Visible|Play|active (0xb), active only (Visible clear: 0x8), and high bits that must stay */
        const uint32_t flags = (i % 7 == 3 ? 0x8u : 0xbu) | 0xa5000000u | (uint32_t)i << 8;
        memcpy(u->inst[i] + 0x54, &flags, 4);
    }
    u->table[11] = NULL; /* a hole in the table (index 11 is on hud01's list) */
}

static uint32_t flags_of(struct fake *u, int i) {
    uint32_t v;
    memcpy(&v, u->inst[i] + 0x54, 4);
    return v;
}

static int listed(const int *list, size_t n, int i) {
    for (size_t k = 0; k < n; ++k)
        if (list[k] == i) return 1;
    return 0;
}

/* one call of class c's stub with the flag byte `flag` on a unit set up as given; checks against the expectation */
static void run(int c, unsigned flag, uint32_t count, int with_table, int with_rgui) {
    static struct fake u, before;
    setup(&u, count, with_table, with_rgui);
    before = u;
    current = &u;
    memset(&seen, 0, sizeof seen);
    image[FLAG_AT] = (unsigned char)flag;
    uint64_t regs[6];
    unsigned char ctx[16];
    const uint64_t result = call_checked(stubs[c], u.unit, ctx, regs);
    static const uint64_t want_regs[6] = {0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull,
                                          0x4444444444444444ull, 0x5555555555555555ull, 0x6666666666666666ull};
    const char *label = class_names[c];
    CHECK(!memcmp(regs, want_regs, sizeof regs), "%s flag %u: callee-saved registers changed", label, flag);
    const int whole = (c == PLINFO || c == GATE) && (flag & 2);
    if (whole) {
        CHECK(seen.calls == 0, "%s flag %u: drawn (%d calls), should be hidden", label, flag, seen.calls);
    } else {
        CHECK(seen.calls == 1, "%s flag %u: %d draw calls", label, flag, seen.calls);
        CHECK(seen.unit == u.unit && seen.ctx == ctx, "%s flag %u: draw arguments changed", label, flag);
        CHECK(result == DRAW_RESULT, "%s flag %u: return value 0x%llx", label, flag, (unsigned long long)result);
        CHECK(seen.aligned, "%s flag %u: stack not 16-byte aligned at the draw", label, flag);
        int hidden = 0;
        for (int i = 0; i < INSTANCES; ++i) {
            const uint32_t was = flags_of(&before, i);
            const int on_list = (c == HUD && (flag & 1) && listed(hud_dialog, COUNT(hud_dialog), i)) ||
                                (c == GUIDE && (flag & 2) && listed(guide_notice, COUNT(guide_notice), i));
            const int hide = with_table && with_rgui && on_list && (uint32_t)i < count && u.table[i] && (was & 1);
            const uint32_t want = hide ? was & ~1u : was;
            hidden += hide;
            CHECK(seen.flags[i] == want, "%s flag %u count %u: instance %d had 0x%08x at the draw, want 0x%08x", label,
                  flag, count, i, seen.flags[i], want);
        }
        if (with_table && with_rgui && count == INSTANCES)
            printf("  %-10s flag %u: drawn, %d instances hidden during the draw\n", label, flag, hidden);
    }
    for (int i = 0; i < INSTANCES; ++i)
        CHECK(flags_of(&u, i) == flags_of(&before, i), "%s flag %u: instance %d is 0x%08x after, was 0x%08x", label,
              flag, i, flags_of(&u, i), flags_of(&before, i));
    CHECK(!memcmp(u.unit, before.unit, sizeof u.unit), "%s flag %u: the unit changed", label, flag);
    if (whole && count == INSTANCES && with_table) printf("  %-10s flag %u: not drawn\n", label, flag);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s patches-litehud.bin\n", argv[0]);
        return 2;
    }
    image = mmap(NULL, IMAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                 -1, 0);
    if (image == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    /* the class draw: movabs rax, fake_draw; jmp rax */
    const uint64_t target = (uint64_t)(uintptr_t)fake_draw;
    image[DRAW_AT] = 0x48;
    image[DRAW_AT + 1] = 0xb8;
    memcpy(image + DRAW_AT + 2, &target, 8);
    image[DRAW_AT + 10] = 0xff;
    image[DRAW_AT + 11] = 0xe0;
    load(argv[1]);
    for (unsigned flag = 0; flag < 256; ++flag) {
        const int verbose = flag < 4;
        for (int c = 0; c < CLASSES; ++c) {
            if (!verbose) {
                const int before = failures;
                run(c, flag, INSTANCES, 1, 1);
                if (failures != before) printf("  (flag 0x%02x)\n", flag);
                continue;
            }
            run(c, flag, INSTANCES, 1, 1);
            run(c, flag, 20, 1, 1); /* hud00's [37] and some of hud01's beyond a small table: skipped */
            run(c, flag, INSTANCES, 0, 1); /* no instance table yet: drawn as is */
            run(c, flag, INSTANCES, 1, 0); /* no rGUI: drawn as is */
        }
    }
    /* the flag's other bits (4 tags, 8 boss and up) are not in this file: only bits 1 and 2 may change anything (the
     * loop above checks every value 0..255 against that) */
    if (failures) printf("lite HUD cave: %d failures\n", failures);
    else puts("lite HUD cave: all cases pass (flag 0..255, 4 classes)");
    return failures ? 1 : 0;
}
