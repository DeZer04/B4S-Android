/* B4S, 2026-12-09 (the cheats' trigger modes, docs/research/cheats.md "Trigger"): runs the drive gauge cave of
 * patches-cheats.bin (tools/bbprobe/make_cheats.py) natively on an x86-64 Linux host, on a fake sPlCtrl, uPlayer and
 * cCharaStatus. The file's writes go to their image offsets in a fake image; the way back from the caves (0x74d89, after
 * the hooked instruction) is a jump to cave_return below, which records the registers, and SetBasaraGauge's body after
 * the basara set cave's replaced prologue (0x1b2ae6) a jump to fake_set_basara (which records the call and clamps as the
 * game does). Each step enters the cave as the hook at 0x74d81 does: r15 sPlCtrl, r14 the slot, rbx the player, the
 * stack 16-byte aligned, junk in the scratch registers. Checked, for the flag modes 0 / 1 Unlimited / 2 Trigger:
 *   - off: nothing written but what the hooked instruction reads (eax = the gauge);
 *   - drive Unlimited: krixsan's gauge = maximum, a negative pending gain cleared;
 *   - drive Trigger: the pending gain becomes the maximum when the combo's hits went up or life went down, never while
 *     Sengoku Drive runs (+0x651) and not later for what happened then, never for a heal, a combo reset or the first
 *     step with another life maximum (a new battle, character or level; the runtime's re-arm writes 0 there);
 *   - basara Trigger: SetBasaraGauge(status, maximum) once when the kills went up, not during the BASARA art
 *     (action 0x64), not for a kill count reset; the basara set cave passes such a call through at mode 2 and makes
 *     any player's value the maximum at mode 1;
 *   - per slot state (r14 0 and 1), the index (+0x181c) out of range or no status: the cave leaves at once;
 *   - callee-saved registers, the stack pointer on the way back, a 16-byte aligned stack at SetBasaraGauge.
 *
 *     cc -O1 -o cheat_trigger_cave_test tools/bbprobe/cheat_trigger_cave_test.c
 *     ./cheat_trigger_cave_test app/src/main/assets/boot/patches-cheats.bin
 *
 * Exit status 0 when every case passes. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#if !defined(__x86_64__) || !defined(__linux__)
#error "x86-64 Linux only (the caves are x86-64 code with the SysV calling convention)"
#endif

#define PATCH_BASE 0x400000u
#define IMAGE_SIZE 0x1540000u
#define FLAGS 0x153df00u
#define STATE 0x153dfa0u
#define DRIVE_ENTRY 0x1063ff0u /* the drive gauge cave (hook 0x74d81) */
#define VOLT_BACK 0x74d89u     /* where the caves go back to */
#define SET_BASARA 0x1b2ae0u
#define SET_BASARA_BODY 0x1b2ae6u
#define SGAME_CTRL 0x13fe178u /* B4S, 2026-12-11: sGameCtrl's instance pointer; +0x81 a mission is running */
#define MISSION_ON 0x81
enum { BASARA = 1, DRIVE = 2 };

static unsigned char *image;
static unsigned char game_ctrl[0x100];

/* the fakes, with the fields the caves read and write */
static unsigned char splctrl[0x800], player[2][0x2000], status[2][0x400];
#define AT(buf, off, type) (*(type *)((buf) + (off)))
#define KILLS(i) AT(splctrl, 0x380 + 4 * (i), uint32_t)
#define HITS(i) AT(splctrl, 0x3d0 + 4 * (i), uint32_t)
#define SHARED AT(splctrl, 0xb1, uint8_t) /* sPlCtrl +0xb1: 0 one gauge and combo for both players */
#define DRIVING AT(splctrl, 0x651, uint8_t)
#define PENDING(i) AT(splctrl, 0x5e4 + 4 * (i), int32_t)
#define GAUGE(i) AT(splctrl, 0x654 + 4 * (i), int32_t)
#define GAUGE_MAX AT(splctrl, 0x65c, int32_t)
#define ACTION(p) AT(player[p], 0x161c, uint32_t)
#define INDEX(p) AT(player[p], 0x181c, uint32_t)
#define STATUS(p) AT(player[p], 0x1c98, void *)
#define LIFE(p) AT(status[p], 0x3b0, int32_t)
#define LIFE_MAX(p) AT(status[p], 0x3b4, int32_t)
#define BASARA_GAUGE(p) AT(status[p], 0x3d8, int32_t)
#define BASARA_MAX(p) AT(status[p], 0x3dc, int32_t)

static struct {
    int calls;
    void *status;
    int32_t value;
    uint64_t rsp;
} sb;
uint64_t sb_rsp; /* set by set_basara_tail */

__attribute__((used)) void fake_set_basara(unsigned char *st, int32_t value) {
    sb.calls++;
    sb.status = st;
    sb.value = value;
    sb.rsp = sb_rsp;
    const int32_t max = AT(st, 0x3dc, int32_t);
    AT(st, 0x3d8, int32_t) = value > max ? max : value; /* SetBasaraGauge's clamp (0x1b2b48) */
}

/* run_cave(entry, r15, r14, rbx, out): out[0] rax, [1] rbx, [2] rbp, [3..6] r12..r15, [7] rsp, all at the way back */
void run_cave(uint64_t entry, void *r15, uint64_t r14, void *rbx, uint64_t *out);
void cave_return(void);
void set_basara_tail(void);
uint64_t out_ptr, saved_rsp;
__asm__(".text\n.globl run_cave\nrun_cave:\n"
        "push %rbx\npush %rbp\npush %r12\npush %r13\npush %r14\npush %r15\n"
        "mov %r8, out_ptr(%rip)\n"
        "mov %rsp, saved_rsp(%rip)\n"
        "sub $8, %rsp\n" /* 16-byte aligned, as inside the voltage update (0x74bf0) at the hook */
        "mov %rsi, %r15\nmov %rdx, %r14\nmov %rcx, %rbx\nmov %rdi, %r11\n"
        "movabs $0x2222222222222222, %rbp\nmovabs $0x3333333333333333, %r12\nmovabs $0x4444444444444444, %r13\n"
        "movabs $0x0badc0de0badc0de, %rax\nmov %rax, %rcx\nmov %rax, %rdx\nmov %rax, %rsi\nmov %rax, %rdi\n"
        "mov %rax, %r8\nmov %rax, %r9\nmov %rax, %r10\n"
        "jmp *%r11\n"
        ".globl cave_return\ncave_return:\n"
        "mov out_ptr(%rip), %r11\n"
        "mov %rax, 0(%r11)\nmov %rbx, 8(%r11)\nmov %rbp, 16(%r11)\nmov %r12, 24(%r11)\n"
        "mov %r13, 32(%r11)\nmov %r14, 40(%r11)\nmov %r15, 48(%r11)\nmov %rsp, 56(%r11)\n"
        "mov saved_rsp(%rip), %rsp\n"
        "pop %r15\npop %r14\npop %r13\npop %r12\npop %rbp\npop %rbx\nret\n"
        ".globl set_basara_tail\nset_basara_tail:\n" /* the basara set cave pushed rbp and r15 (the replaced prologue) */
        "pop %r15\npop %rbp\n"
        "mov %rsp, sb_rsp(%rip)\n"
        "jmp fake_set_basara\n");

static int failures, cases;
#define CHECK(cond, ...) do { ++cases; if (!(cond)) { ++failures; printf("  FAIL " __VA_ARGS__); printf("\n"); } } while (0)

static void jump_stub(uint32_t at, void (*to)(void)) { /* movabs r11, to; jmp r11 */
    const uint64_t target = (uint64_t)(uintptr_t)to;
    image[at] = 0x49;
    image[at + 1] = 0xbb;
    memcpy(image + at + 2, &target, 8);
    image[at + 10] = 0x41;
    image[at + 11] = 0xff;
    image[at + 12] = 0xe3;
}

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
    for (uint64_t k = 0; k < head[1]; ++k) {
        uint64_t w[2];
        unsigned char data[4096];
        if (fread(w, 8, 2, f) != 2 || !w[1] || w[1] > sizeof data || fread(data, 1, w[1], f) != w[1] ||
            w[0] + w[1] > IMAGE_SIZE) {
            fprintf(stderr, "%s: bad entry\n", path);
            exit(2);
        }
        memcpy(image + w[0], data, w[1]);
    }
    fclose(f);
    if (image[DRIVE_ENTRY] != 0x80 || image[DRIVE_ENTRY + 6] != 1 || image[0x74d81] != 0xe9) {
        fprintf(stderr, "%s: no mode test at the drive gauge cave (an older patches-cheats.bin?)\n", path);
        exit(2);
    }
}

static uint64_t regs[8];
static unsigned char prev_state[0x20];

/* one voltage update step for slot r14 (player r14); checks what every step must keep */
static int32_t step(int slot, const char *what) {
    memcpy(prev_state, image + STATE, sizeof prev_state);
    memset(regs, 0, sizeof regs);
    run_cave((uint64_t)(uintptr_t)(image + DRIVE_ENTRY), splctrl, (uint64_t)slot, player[slot], regs);
    CHECK(regs[1] == (uint64_t)(uintptr_t)player[slot] && regs[2] == 0x2222222222222222ull &&
          regs[3] == 0x3333333333333333ull && regs[4] == 0x4444444444444444ull && regs[5] == (uint64_t)slot &&
          regs[6] == (uint64_t)(uintptr_t)splctrl, "%s: callee-saved registers changed", what);
    CHECK(regs[7] == saved_rsp - 8, "%s: the stack pointer moved (0x%llx, want 0x%llx)", what,
          (unsigned long long)regs[7], (unsigned long long)(saved_rsp - 8));
    CHECK((int32_t)regs[0] == GAUGE(slot), "%s: eax %d, want the gauge %d (the hooked instruction)", what,
          (int32_t)regs[0], GAUGE(slot));
    return (int32_t)regs[0];
}

static void reset(void) {
    memset(splctrl, 0, sizeof splctrl);
    memset(player, 0, sizeof player);
    memset(status, 0, sizeof status);
    memset(image + FLAGS, 0, 0x100);
    SHARED = 1;
    GAUGE_MAX = 1000;
    for (int p = 0; p < 2; ++p) {
        INDEX(p) = (uint32_t)p;
        AT(player[p], 0x1820, uint32_t) = (uint32_t)p;
        STATUS(p) = status[p];
        LIFE_MAX(p) = 20000 + p;
        LIFE(p) = LIFE_MAX(p);
        BASARA_MAX(p) = 300;
        AT(status[p], 0x148, uint8_t) = (uint8_t)(1 << p); /* a player (P1, P2) */
        ACTION(p) = 1;
    }
    memset(&sb, 0, sizeof sb);
}

static void flags(int basara, int drive) {
    image[FLAGS + BASARA] = (unsigned char)basara;
    image[FLAGS + DRIVE] = (unsigned char)drive;
}

static void mode_off(void) {
    puts("off (0 / 0)");
    reset();
    GAUGE(0) = 400;
    PENDING(0) = -7;
    HITS(0) = 5;
    KILLS(0) = 3;
    step(0, "off, first");
    HITS(0) = 9;
    KILLS(0) = 4;
    LIFE(0) -= 100;
    step(0, "off, events");
    unsigned char zero[0x20] = {0};
    CHECK(!memcmp(image + STATE, zero, sizeof zero), "off: the trigger state was written");
    CHECK(PENDING(0) == -7 && GAUGE(0) == 400 && BASARA_GAUGE(0) == 0 && sb.calls == 0, "off: something changed");
}

static void drive_unlimited(void) {
    puts("drive Unlimited (0 / 1): krixsan's 7c");
    reset();
    flags(0, 1);
    GAUGE(0) = 400;
    PENDING(0) = -7;
    step(0, "unlimited");
    CHECK(GAUGE(0) == 1000 && PENDING(0) == 0, "unlimited: gauge %d pending %d, want 1000 0", GAUGE(0), PENDING(0));
    PENDING(0) = 5;
    step(0, "unlimited, positive pending");
    CHECK(GAUGE(0) == 1000 && PENDING(0) == 5, "unlimited: a positive pending gain changed (%d)", PENDING(0));
    GAUGE_MAX = 0;
    GAUGE(0) = 3;
    step(0, "unlimited, no maximum");
    CHECK(GAUGE(0) == 3, "unlimited: gauge written with no maximum");
    unsigned char zero[0x20] = {0};
    CHECK(!memcmp(image + STATE, zero, sizeof zero), "unlimited: the trigger state was written");
}

/* the game's own step after the cave (0x74d89..0x74df6): gauge += pending, clamped to [0, max], pending cleared */
static void game_step(int i) {
    int32_t g = GAUGE(i) + PENDING(i);
    if (g >= GAUGE_MAX) g = GAUGE_MAX;
    else if (g < 0) g = 0;
    GAUGE(i) = g;
    PENDING(i) = 0;
}

static void drive_trigger(void) {
    puts("drive Trigger (0 / 2)");
    reset();
    flags(0, 2);
    HITS(1) = 7;
    LIFE(1) = 15000;
    GAUGE(1) = 100;
    step(1, "trigger, first step");
    CHECK(PENDING(1) == 0, "trigger: the first step (state 0) filled the gauge");
    CHECK(AT(image + STATE + 16, 0, int32_t) == LIFE_MAX(1) && AT(image + STATE + 16, 8, uint32_t) == 7 &&
          AT(image + STATE + 16, 12, int32_t) == 15000, "trigger: slot 1's state not taken");
    step(1, "trigger, no change");
    CHECK(PENDING(1) == 0, "trigger: filled with no event");
    HITS(1) = 8;
    step(1, "trigger, a hit");
    CHECK(PENDING(1) == 1000, "trigger: a hit: pending %d, want the maximum", PENDING(1));
    game_step(1);
    CHECK(GAUGE(1) == 1000, "trigger: the game's step left the gauge at %d", GAUGE(1));
    GAUGE(1) = 200; /* used up: Sengoku Drive ran and drained it */
    step(1, "trigger, after use");
    CHECK(PENDING(1) == 0, "trigger: filled again with no event");
    LIFE(1) -= 250;
    step(1, "trigger, hit by an enemy");
    CHECK(PENDING(1) == 1000, "trigger: life down: pending %d", PENDING(1));
    game_step(1);
    GAUGE(1) = 200;
    LIFE(1) += 500;
    step(1, "trigger, a heal");
    CHECK(PENDING(1) == 0, "trigger: a heal filled the gauge");
    HITS(1) = 0;
    step(1, "trigger, the combo ends");
    CHECK(PENDING(1) == 0, "trigger: a combo reset filled the gauge");
    DRIVING = 1;
    PENDING(1) = -3; /* Sengoku Drive's own drain */
    HITS(1) = 4;
    LIFE(1) -= 10;
    step(1, "trigger, events while Sengoku Drive runs");
    CHECK(PENDING(1) == -3, "trigger: filled while Sengoku Drive runs (pending %d)", PENDING(1));
    DRIVING = 0;
    PENDING(1) = 0;
    step(1, "trigger, after Sengoku Drive");
    CHECK(PENDING(1) == 0, "trigger: events from Sengoku Drive's time filled the gauge later");
    LIFE_MAX(1) = 18000; /* another battle or character */
    LIFE(1) = 18000 - 1;
    step(1, "trigger, another life maximum");
    CHECK(PENDING(1) == 0, "trigger: a new life maximum filled the gauge");
    LIFE(1) -= 1;
    step(1, "trigger, then a hit taken");
    CHECK(PENDING(1) == 1000, "trigger: life down after the re-sync: pending %d", PENDING(1));
    PENDING(1) = 0;
    memset(image + STATE + 16, 0, 4); /* the runtime's re-arm (b4s_cheat_set) */
    HITS(1) = 50;
    LIFE(1) -= 100;
    step(1, "trigger, re-armed");
    CHECK(PENDING(1) == 0, "trigger: the re-armed step filled the gauge");
    GAUGE(1) = 1000;
    HITS(1) = 51;
    step(1, "trigger, already full");
    CHECK(PENDING(1) == 1000, "trigger: a hit with the gauge full");
    game_step(1);
    CHECK(GAUGE(1) == 1000, "trigger: a full gauge became %d", GAUGE(1));
    /* slot 0 keeps its own state */
    unsigned char slot1[16];
    memcpy(slot1, image + STATE + 16, 16);
    HITS(0) = 3;
    step(0, "trigger, slot 0 first");
    HITS(0) = 4;
    step(0, "trigger, slot 0 hit");
    CHECK(PENDING(0) == 1000 && PENDING(1) == 0, "trigger: slot 0's hit: pending %d / %d", PENDING(0), PENDING(1));
    CHECK(!memcmp(slot1, image + STATE + 16, 16), "trigger: slot 0 changed slot 1's state");
    /* one gauge and combo for both players (sPlCtrl +0xb1 = 0): both index 0 */
    reset();
    flags(0, 2);
    SHARED = 0;
    INDEX(1) = 0;
    step(1, "shared, first");
    LIFE(1) -= 5;
    step(1, "shared, player 2 hit");
    CHECK(PENDING(0) == 1000 && PENDING(1) == 0, "shared: player 2's hit filled pending %d / %d", PENDING(0),
          PENDING(1));
    /* the index out of range, no status: the cave leaves at once */
    reset();
    flags(2, 2);
    INDEX(0) = 2;
    step(0, "index 2");
    INDEX(0) = 0xffffffffu;
    step(0, "index -1");
    INDEX(0) = 0;
    STATUS(0) = NULL;
    step(0, "no status");
    unsigned char zero[0x20] = {0};
    CHECK(!memcmp(image + STATE, zero, sizeof zero) && sb.calls == 0 && PENDING(0) == 0,
          "trigger: a bad index or no status reached the state");
}

static void basara_trigger(void) {
    puts("basara Trigger (2 / 0) and with drive Unlimited (2 / 1)");
    for (int drive = 0; drive <= 1; ++drive) {
        reset();
        flags(2, drive);
        KILLS(0) = 10;
        step(0, "basara, first");
        CHECK(sb.calls == 0, "basara: the first step called SetBasaraGauge");
        step(0, "basara, no kill");
        CHECK(sb.calls == 0, "basara: called with no kill");
        KILLS(0) = 11;
        BASARA_GAUGE(0) = 40;
        step(0, "basara, a kill");
        CHECK(sb.calls == 1 && sb.status == status[0] && sb.value == 300 && BASARA_GAUGE(0) == 300,
              "basara: a kill: %d calls, value %d, gauge %d", sb.calls, sb.value, BASARA_GAUGE(0));
        CHECK((sb.rsp & 15) == 8, "basara: SetBasaraGauge entered with rsp %% 16 = %llu (want 8)",
              (unsigned long long)(sb.rsp & 15));
        CHECK(PENDING(0) == 0, "basara: a kill touched the drive gauge");
        if (drive) CHECK(GAUGE(0) == 1000, "basara with drive Unlimited: the drive gauge is %d", GAUGE(0));
        BASARA_GAUGE(0) = 0; /* the BASARA art used it */
        ACTION(0) = 0x64;
        KILLS(0) = 30;
        step(0, "basara, kills during the art");
        CHECK(sb.calls == 1 && BASARA_GAUGE(0) == 0, "basara: filled during the BASARA art");
        ACTION(0) = 1;
        step(0, "basara, after the art");
        CHECK(sb.calls == 1, "basara: the art's kills filled the gauge later");
        KILLS(0) = 31;
        step(0, "basara, a kill after the art");
        CHECK(sb.calls == 2 && BASARA_GAUGE(0) == 300, "basara: the next kill: %d calls", sb.calls);
        KILLS(0) = 0; /* a new battle */
        step(0, "basara, kills reset");
        CHECK(sb.calls == 2, "basara: a kill count reset called SetBasaraGauge");
        HITS(0) = 5;
        LIFE(0) -= 10;
        step(0, "basara, drive events");
        CHECK(PENDING(0) == 0, "basara: drive at mode %d filled on a hit", drive);
        CHECK(sb.calls == 2, "basara: a hit called SetBasaraGauge");
    }
    /* both at Trigger: a kill and a hit in one step */
    reset();
    flags(2, 2);
    step(0, "both, first");
    KILLS(0) = 1;
    HITS(0) = 1;
    step(0, "both, a kill and a hit");
    CHECK(sb.calls == 1 && PENDING(0) == 1000, "both: %d calls, pending %d", sb.calls, PENDING(0));
}

/* SetBasaraGauge called by the game, through the hook at 0x1b2ae0 and the basara set cave */
uint64_t call_set_basara(uint64_t fn, void *st, int32_t value);
__asm__(".text\n.globl call_set_basara\ncall_set_basara:\n"
        "sub $8, %rsp\n" /* the caller's alignment: the call below pushes the return address */
        "mov %rdi, %rax\nmov %rsi, %rdi\nmov %edx, %esi\ncall *%rax\nadd $8, %rsp\nret\n");

static void basara_set_cave(void) {
    puts("SetBasaraGauge through the basara set cave");
    for (int mode = 0; mode <= 2; ++mode) {
        reset();
        flags(mode, 0);
        call_set_basara((uint64_t)(uintptr_t)(image + SET_BASARA), status[0], 17);
        const int32_t want = mode == 1 ? 300 : 17;
        CHECK(sb.calls == 1 && sb.value == want, "set cave, mode %d: value %d, want %d", mode, sb.value, want);
        /* B4S, 2026-12-11 (the battle gate): no mission running, the game's value */
        game_ctrl[MISSION_ON] = 0;
        call_set_basara((uint64_t)(uintptr_t)(image + SET_BASARA), status[0], 17);
        CHECK(sb.value == 17, "set cave, mode %d, no mission: the value became %d", mode, sb.value);
        game_ctrl[MISSION_ON] = 1;
        AT(status[0], 0x148, uint8_t) = 0; /* not a player */
        call_set_basara((uint64_t)(uintptr_t)(image + SET_BASARA), status[0], 17);
        CHECK(sb.value == 17, "set cave, mode %d: a non-player's value became %d", mode, sb.value);
    }
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s patches-cheats.bin\n", argv[0]);
        return 2;
    }
    image = mmap(NULL, IMAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                 -1, 0);
    if (image == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    load(argv[1]);
    /* B4S, 2026-12-11: the battle gate (make_cheats.py BATTLE_FACTS): sGameCtrl's instance with a mission running */
    *(void **)(image + SGAME_CTRL) = game_ctrl;
    game_ctrl[MISSION_ON] = 1;
    jump_stub(VOLT_BACK, cave_return);
    jump_stub(SET_BASARA_BODY, set_basara_tail);
    mode_off();
    drive_unlimited();
    drive_trigger();
    basara_trigger();
    basara_set_cave();
    if (failures) printf("cheat trigger caves: %d of %d checks failed\n", failures, cases);
    else printf("cheat trigger caves: all %d checks pass\n", cases);
    return failures ? 1 : 0;
}
