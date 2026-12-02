/* Headless "fake GPU" standing in for the PC port's GPU library (pcport/gpu/bbgpu.h).
 *
 * It serves the game's GPU-side imports (GnmDriver, VideoOut, AvPlayer) without rendering, but
 * executes every PM4 packet whose effect the CPU can observe, so the game's frame loop keeps
 * running: end-of-pipe/end-of-shader label writes (EVENT_WRITE_EOP/EOS, RELEASE_MEM), WRITE_DATA,
 * DMA_DATA memory copies/fills and indirect buffers, on the graphics ring and on compute queues.
 * Draws and dispatches are skipped, so the GPU "finishes" every frame instantly and the measured
 * frame rate is the CPU side alone (FEX + HLE).
 *
 * Functions that write fixed-size packets into space the game reserved (shader setup, markers,
 * flip waits, default hardware state) fill it with type-2 NOPs, so the walker never parses
 * leftovers.
 *
 * B4S_GATE_EXIT=1 exits at the first submission (Phase 1 gate part 1); by default the game keeps
 * running and the loop rate is logged once per second (gate part 2). */
#include "gpu/bbgpu.h"
#include "log.h"
#include "runtime.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef uint64_t u64;
typedef uint32_t u32;

#define PM4_NOP_TYPE2 0x80000000u

static atomic_uint_fast64_t submits, flips, labels_written, packets_seen, draws, dispatches;
static u64 boot_ns, last_report_ns, last_report_flips, last_report_hle, last_report_draws, last_report_dispatches;
static pthread_mutex_t gpu_lock = PTHREAD_MUTEX_INITIALIZER;

static u64 now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000000u + (u64)t.tv_nsec;
}

/* ---- PM4 execution: only the effects the CPU can see ---- */
void b4s_label_written(void *address, uint32_t num_bytes); /* b4s/label_wait.c: wakes guest threads waiting on it */
static void store_label(u64 address, u64 value, u32 bytes) {
    if (address < 0x10000) return;
    if (bytes == 8) __atomic_store_n((u64 *)(uintptr_t)address, value, __ATOMIC_RELEASE);
    else __atomic_store_n((u32 *)(uintptr_t)address, (u32)value, __ATOMIC_RELEASE);
    b4s_label_written((void *)(uintptr_t)address, bytes);
    atomic_fetch_add(&labels_written, 1);
}

/* data_sel: 1 = 32-bit data, 2 = 64-bit data, 3 = GPU clock, 4 = perf counter (100 MHz units). */
static void signal_fence(u64 address, u32 data_sel, u32 lo, u32 hi) {
    switch (data_sel) {
    case 1: store_label(address, lo, 4); break;
    case 2: store_label(address, lo | (u64)hi << 32, 8); break;
    case 3:
    case 4: store_label(address, now_ns() / 10, 8); break;
    default: break; /* none, GDS */
    }
}

static void run_pm4(const u32 *cmd, u64 dwords, int depth) {
    if (!cmd || depth > 4) return;
    u64 i = 0;
    while (i < dwords) {
        const u32 h = cmd[i];
        const u32 type = h >> 30;
        if (type == 2) { ++i; continue; }
        if (type == 0) { i += ((h >> 16) & 0x3fff) + 2; continue; }
        if (type != 3) { ++i; continue; }
        const u32 count = (h >> 16) & 0x3fff, op = (h >> 8) & 0xff;
        const u64 len = (u64)count + 2;
        if (i + len > dwords) break;
        const u32 *b = cmd + i + 1;
        atomic_fetch_add(&packets_seen, 1);
        switch (op) {
        case 0x47: /* EVENT_WRITE_EOP: ctl, addr_lo, data_control(addr_hi:16, data_sel:29-31), data_lo, data_hi */
            if (count >= 4) signal_fence(b[1] | (u64)(b[2] & 0xffff) << 32, b[2] >> 29, b[3], b[4]);
            break;
        case 0x48: /* EVENT_WRITE_EOS: ctl, addr_lo, cmd_info(addr_hi:16, command:29-31), data */
            if (count >= 3 && (b[2] >> 29) == 2) store_label(b[1] | (u64)(b[2] & 0xffff) << 32, b[3], 4);
            break;
        case 0x49: /* RELEASE_MEM: dw1, dw2(data_sel:29-31), addr_lo, addr_hi, data_lo, data_hi */
            if (count >= 5) signal_fence(b[2] | (u64)b[3] << 32, b[1] >> 29, b[4], b[5]);
            break;
        case 0x37: { /* WRITE_DATA: control(dst_sel:8-11), addr_lo, addr_hi, data... */
            const u32 dst_sel = (b[0] >> 8) & 0xf;
            if (count >= 3 && (dst_sel == 2 || dst_sel == 5)) {
                u32 *dst = (u32 *)(uintptr_t)(b[1] | (u64)b[2] << 32);
                if ((uintptr_t)dst >= 0x10000) {
                    for (u32 k = 0; k < count - 2; ++k) __atomic_store_n(dst + k, b[3 + k], __ATOMIC_RELEASE);
                    atomic_fetch_add(&labels_written, 1);
                }
            }
            break;
        }
        case 0x50: { /* DMA_DATA: flags(dst_sel:20-21, src_sel:29-30), src/data, src_hi, dst_lo, dst_hi,
                      * command(num_bytes:0-20, sas:26, das:27): sas/das = 1 means a register address */
            if (count < 5) break;
            const u32 dst_sel = (b[0] >> 20) & 3, src_sel = (b[0] >> 29) & 3, bytes = b[5] & 0x1fffff;
            const u32 sas = (b[5] >> 26) & 1, das = (b[5] >> 27) & 1;
            if (dst_sel != 0 && dst_sel != 3) break; /* GDS */
            if (das || ((src_sel == 0 || src_sel == 3) && sas)) break; /* register writes/reads: GPU state only */
            unsigned char *dst = (unsigned char *)(uintptr_t)(b[3] | (u64)b[4] << 32);
            if ((uintptr_t)dst < 0x10000 || !bytes) break;
            if (src_sel == 2) { /* fill with a dword */
                for (u32 k = 0; k + 4 <= bytes; k += 4) memcpy(dst + k, &b[1], 4);
            } else if (src_sel == 0 || src_sel == 3) {
                const unsigned char *src = (const unsigned char *)(uintptr_t)(b[1] | (u64)b[2] << 32);
                if ((uintptr_t)src >= 0x10000) memmove(dst, src, bytes);
            }
            break;
        }
        case 0x24: /* DRAW_INDIRECT */
        case 0x25: /* DRAW_INDEX_INDIRECT */
        case 0x27: /* DRAW_INDEX_2 */
        case 0x2d: /* DRAW_INDEX_AUTO */
        case 0x2e: /* DRAW_INDEX_IMMD */
        case 0x30: /* DRAW_INDEX_MULTI_AUTO */
        case 0x35: /* DRAW_INDEX_OFFSET_2 */
        case 0x38: /* DRAW_INDEX_MULTI_INDIRECT */
            atomic_fetch_add(&draws, 1);
            break;
        case 0x15: /* DISPATCH_DIRECT */
        case 0x16: /* DISPATCH_INDIRECT */
            atomic_fetch_add(&dispatches, 1);
            break;
        case 0x3f: /* INDIRECT_BUFFER: base_lo, base_hi:16, size:0-19 (dwords) */
        case 0x33: /* INDIRECT_BUFFER_CONST */
            if (count >= 2) run_pm4((const u32 *)(uintptr_t)(b[0] | (u64)(b[1] & 0xffff) << 32), b[2] & 0xfffff, depth + 1);
            break;
        default: break; /* draws, dispatches, register state, waits: nothing the CPU sees */
        }
        i += len;
    }
}

static void report(void) {
    const u64 now = now_ns();
    if (now - last_report_ns < 1000000000u) return;
    const u64 f = atomic_load(&flips), hle = b4s_cpu_hle_calls();
    const double s = (now - last_report_ns) / 1e9;
    LOG_INFO("fakegpu", "loop %.1f fps (CPU side), %llu flips, %llu submits, %.0fk HLE calls/s, %llu labels",
             (f - last_report_flips) / s, (unsigned long long)f, (unsigned long long)atomic_load(&submits),
             (hle - last_report_hle) / s / 1000, (unsigned long long)atomic_load(&labels_written));
    /* The renderer's B4S_GPU_STATS line (same format), so tools/phone/bench_battle.sh can tell
     * the game's screens apart by their draw counts with this binary too. */
    const u64 d = atomic_load(&draws), c = atomic_load(&dispatches), frames = f - last_report_flips;
    if (frames)
        printf("GPU stats: %.1f frames/s, %.0f draws and %.0f dispatches per frame\n", frames / s,
               (double)(d - last_report_draws) / frames, (double)(c - last_report_dispatches) / frames);
    last_report_ns = now; last_report_flips = f; last_report_hle = hle;
    last_report_draws = d; last_report_dispatches = c;
}

static void gate(const char *what) {
    if (atomic_fetch_add(&submits, 1) == 0) {
        LOG_INFO("gate", "GATE REACHED: first %s after %.1f s of guest execution (%llu HLE calls)", what,
                 (now_ns() - boot_ns) / 1e9, (unsigned long long)b4s_cpu_hle_calls());
        last_report_ns = now_ns();
        const char *exit_env = getenv("B4S_GATE_EXIT");
        if (exit_env && !strcmp(exit_env, "1")) { fflush(NULL); _exit(0); }
    }
}

static void run_buffers(u32 count, const u32 *const *dcbs, const u32 *dcb_bytes) {
    pthread_mutex_lock(&gpu_lock);
    for (u32 n = 0; n < count && dcbs && dcb_bytes; ++n) run_pm4(dcbs[n], dcb_bytes[n] / 4, 0);
    pthread_mutex_unlock(&gpu_lock);
}

/* ---- GnmDriver ---- */
static u64 ret_zero(void) { return 0; }
static u64 ret_one(void) { return 1; }
static u64 identity(u64 x) { return x; }

static u64 submit(u64 count, u64 dcbs, u64 dcb_sizes) {
    gate("sceGnmSubmitCommandBuffers");
    run_buffers((u32)count, (const u32 *const *)(uintptr_t)dcbs, (const u32 *)(uintptr_t)dcb_sizes);
    report();
    return 0;
}
static u64 submit_and_flip(u64 count, u64 dcbs, u64 dcb_sizes) {
    gate("sceGnmSubmitAndFlipCommandBuffers");
    run_buffers((u32)count, (const u32 *const *)(uintptr_t)dcbs, (const u32 *)(uintptr_t)dcb_sizes);
    atomic_fetch_add(&flips, 1);
    report();
    return 0;
}
static u64 request_flip_and_submit_done(void) { atomic_fetch_add(&flips, 1); report(); return 0; }

/* Packet writers: the reserved `size` dwords become type-2 NOPs. */
static u64 fill_nops(u64 cmdbuf, u64 size) {
    u32 *p = (u32 *)(uintptr_t)cmdbuf;
    if (p) for (u64 k = 0; k < (size & 0xffffffffu); ++k) p[k] = PM4_NOP_TYPE2;
    return 0;
}
static u64 default_hw_state(u64 cmdbuf, u64 size) {
    if ((size & 0xffffffffu) < 0x100) return 0;
    fill_nops(cmdbuf, 0x100);
    return 0x100; /* dwords written, as the PS4 driver returns */
}

/* Compute queues: rings the game fills and announces with DingDong. */
typedef struct { const u32 *ring; u32 size_dw, offs_dw; u32 *read_ptr; } ComputeQueue;
static ComputeQueue queues[64];

static u64 map_compute_queue(u64 pipe, u64 queue, u64 ring_base, u64 ring_size_dw, u64 read_ptr) {
    (void)pipe; (void)queue;
    pthread_mutex_lock(&gpu_lock);
    for (u32 v = 0; v < 64; ++v) {
        if (queues[v].ring) continue;
        queues[v] = (ComputeQueue){(const u32 *)(uintptr_t)ring_base, (u32)ring_size_dw, 0, (u32 *)(uintptr_t)read_ptr};
        if (queues[v].read_ptr) *queues[v].read_ptr = 0;
        pthread_mutex_unlock(&gpu_lock);
        return v + 1; /* vqid in [1..64] */
    }
    pthread_mutex_unlock(&gpu_lock);
    return (u64)(int64_t)(int32_t)0x80d15003; /* no free queue */
}
static u64 unmap_compute_queue(u64 vqid) {
    pthread_mutex_lock(&gpu_lock);
    if (vqid >= 1 && vqid <= 64) memset(&queues[vqid - 1], 0, sizeof queues[0]);
    pthread_mutex_unlock(&gpu_lock);
    return 0;
}
static u64 ding_dong(u64 vqid, u64 next_offs_dw) {
    if (vqid < 1 || vqid > 64) return 0;
    pthread_mutex_lock(&gpu_lock);
    ComputeQueue *q = &queues[vqid - 1];
    const u32 next = (u32)next_offs_dw;
    if (q->ring && next != q->offs_dw) {
        if (next < q->offs_dw) { /* wrapped: run to the end of the ring, then from its start */
            run_pm4(q->ring + q->offs_dw, q->size_dw - q->offs_dw, 0);
            q->offs_dw = 0;
        }
        run_pm4(q->ring + q->offs_dw, next - q->offs_dw, 0);
        q->offs_dw = next;
        if (q->read_ptr) __atomic_store_n(q->read_ptr, next, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&gpu_lock);
    return 0;
}
static u64 tess_ring_base(void) {
    static void *ring;
    if (!ring) ring = runtime_low_map(1 << 20, PROT_READ | PROT_WRITE); /* guest-visible, below 1 TiB */
    return (u64)(uintptr_t)ring;
}

/* ---- VideoOut ---- */
static u64 video_out_open(void) { return 1; }
static u64 register_buffers(u64 handle, u64 start) { (void)handle; return start; }

/* ---- AvPlayer: every movie is already over (the game skips intros) ---- */
static uint64_t player_handle[8];
static u64 av_init(void) { return (u64)(uintptr_t)player_handle; }

typedef struct {
    const char *name;
    u64 (*fn)();
} Impl;

static const Impl impls[] = {
    {"sceGnmAreSubmitsAllowed", (u64(*)())ret_one},
    {"sceGnmGetTheTessellationFactorRingBufferBaseAddress", (u64(*)())tess_ring_base},
    {"sceGnmLogicalCuIndexToPhysicalCuIndex", (u64(*)())identity},
    {"sceGnmLogicalCuMaskToPhysicalCuMask", (u64(*)())identity},
    {"sceGnmMapComputeQueue", (u64(*)())map_compute_queue},
    {"sceGnmMapComputeQueueWithPriority", (u64(*)())map_compute_queue},
    {"sceGnmUnmapComputeQueue", (u64(*)())unmap_compute_queue},
    {"sceGnmDingDong", (u64(*)())ding_dong},
    {"sceGnmSubmitCommandBuffers", (u64(*)())submit},
    {"sceGnmSubmitAndFlipCommandBuffers", (u64(*)())submit_and_flip},
    {"sceGnmRequestFlipAndSubmitDone", (u64(*)())request_flip_and_submit_done},
    {"sceGnmDrawInitDefaultHardwareState200", (u64(*)())default_hw_state},
    {"sceGnmDispatchInitDefaultHardwareState", (u64(*)())default_hw_state},
    {"sceGnmSetCsShader", (u64(*)())fill_nops},
    {"sceGnmSetEsShader", (u64(*)())fill_nops},
    {"sceGnmSetGsShader", (u64(*)())fill_nops},
    {"sceGnmSetHsShader", (u64(*)())fill_nops},
    {"sceGnmSetLsShader", (u64(*)())fill_nops},
    {"sceGnmSetPsShader", (u64(*)())fill_nops},
    {"sceGnmSetVsShader", (u64(*)())fill_nops},
    {"sceGnmUpdateGsShader", (u64(*)())fill_nops},
    {"sceGnmUpdateHsShader", (u64(*)())fill_nops},
    {"sceGnmUpdatePsShader", (u64(*)())fill_nops},
    {"sceGnmUpdateVsShader", (u64(*)())fill_nops},
    {"sceGnmInsertPushMarker", (u64(*)())fill_nops},
    {"sceGnmInsertPopMarker", (u64(*)())fill_nops},
    {"sceGnmInsertSetMarker", (u64(*)())fill_nops},
    {"sceGnmInsertPushColorMarker", (u64(*)())fill_nops},
    {"sceGnmInsertSetColorMarker", (u64(*)())fill_nops},
    {"sceGnmInsertWaitFlipDone", (u64(*)())fill_nops},
    {"sceVideoOutOpen", (u64(*)())video_out_open},
    {"sceVideoOutRegisterBuffers", (u64(*)())register_buffers},
    {"sceAvPlayerInit", (u64(*)())av_init},
    /* Everything else (captures, equeue events, mip stats, movie queries: IsActive = false,
     * Get*Data = false) returns 0. */
};

static const struct {
    const char *import, *name;
} table[] = {
#include "gpu_headless_table.inc"
};

void bbgpu_register_kernel(void) {}

int bbgpu_init(const BbGpuConfig *config) {
    boot_ns = now_ns();
    LOG_INFO("gpu", "fake GPU (PM4 labels only, no rendering) for '%s' (%s), SDK 0x%08x", config->title, config->serial,
             config->sdk_version);
    return 0;
}

/* The renderer's MediaCodec AvPlayer (gpu/compat/avplayer_android.cpp, built standalone): the
 * title screen's background is a movie, and without its frames the game never leaves the title. */
uintptr_t b4s_avplayer_resolve(const char *nid);

uintptr_t bbgpu_resolve(const char *scoped_nid) {
    const char *library = strchr(scoped_nid, '#');
    if (library && !strncmp(library + 1, "libSceAvPlayer", 14)) {
        char nid[16] = {0};
        memcpy(nid, scoped_nid, (size_t)(library - scoped_nid) < sizeof nid - 1 ? (size_t)(library - scoped_nid) : sizeof nid - 1);
        const uintptr_t fn = b4s_avplayer_resolve(nid);
        if (fn) return fn;
    }
    for (size_t i = 0; i < sizeof table / sizeof *table; ++i) {
        if (strcmp(table[i].import, scoped_nid)) continue;
        for (size_t j = 0; j < sizeof impls / sizeof *impls; ++j)
            if (!strcmp(impls[j].name, table[i].name)) return (uintptr_t)impls[j].fn;
        return (uintptr_t)ret_zero;
    }
    return 0;
}

unsigned bbgpu_symbol_count(void) { return (unsigned)(sizeof table / sizeof *table); }
int bbgpu_handle_fault(void *ucontext, void *address) { (void)ucontext; (void)address; return 0; }
void bbgpu_dump_guest_writes(void *ucontext) { (void)ucontext; }
int bbgpu_text_input_begin(const char *initial_utf8, const char *prompt_utf8) { (void)initial_utf8; (void)prompt_utf8; return -1; }
int bbgpu_text_input_poll(char *out_utf8, uint64_t size) { (void)out_utf8; (void)size; return -1; }
int bbgpu_overlay_captures_input(void) { return 0; }
int bbgpu_pad_rescan_take(void) { return 0; }
void bbgpu_notify(const char *title_utf8, const char *name_utf8, const char *detail_utf8, int kind, const void *png, uint64_t png_size) {
    (void)png; (void)png_size; (void)kind;
    LOG_INFO("notify", "%s: %s %s", title_utf8 ? title_utf8 : "", name_utf8 ? name_utf8 : "", detail_utf8 ? detail_utf8 : "");
}
void bbgpu_patch_image(unsigned char *image, uint64_t size) { (void)image; (void)size; }
