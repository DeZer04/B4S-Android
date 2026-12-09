/* Basara 4 PC - by Razz.   Copyright (C) 2026 Razz.   GPL-2.0-or-later (LICENSE, NOTICE.md).
 *
 * Ngs2: a software sound graph. Sampler voices (PCM16, float, ATRAC9 through LibAtrac9, with
 * repeats, skip samples, pitch and streaming rings), submixers that call the game's own effect
 * callbacks, and masterers that write the buffers handed to AudioOut. Reverb, EQ and filters
 * are not applied. Written for Sengoku Basara 4 Sumeragi (CUSA01159); the behaviour of the PS4
 * calls was worked out from the game's own use of them, with shadPS4's headers as the reference
 * for structure layouts.
 *
 * B4S, 2026-12-01: taken from razzconnect/basara4-native-pc, commit 2101b12, src/runtime_offline.c
 * lines 437-1829 (the Ngs2 part; the rest of that file is not used). Chosen at start with
 * B4S_NGS2=graph|legacy (krixsan's runtime_ngs2.inc). Default graph since 2026-12-01 evening: on the
 * phone legacy's battle sound was garbled, and it never drained the intro movie's voice (the game
 * stopped feeding the movie after 1.8 s). Changes for the phone:
 *  - Handles are checked against a registry of the systems, racks and voice arrays this file made
 *    before they are dereferenced (a stray handle used to be read for its magic: a native SIGSEGV
 *    on arm64); destroyed systems and racks keep their memory, so a late handle fails the check.
 *  - Guest pointers (parameter lists, matrix levels, waveform blocks and data, render buffers,
 *    state outputs) are probed before use (process_vm_readv through compat_read_own_memory, with a
 *    cache of pages already seen readable).
 *  - The game's user effect callbacks run as guest calls through FEX (B4S_GUEST_CALL1), not as
 *    native function pointers.
 *  - Logging (B4S_NGS2_LOG=1): off by default, written to app-private storage
 *    ($B4S_PRIVATE_DIR/ngs2.log, or B4S_NGS2_LOG=<path>), fully buffered and flushed every 5 s
 *    outside the graph's lock; never a flush per line. Razz's WAV capture, call-site tracking
 *    (__builtin_return_address is our trampoline here) and AvPlayer trace are left out.
 *  - A render clears only the channels a voice uses, not all eight.
 *  - A render gathers the playing voices once and runs its passes over that list; a voice's
 *    sample buffers live in a separate per-rack allocation, so walking the voices stays cheap
 *    (phone, battle: SystemRender ~480 ms a second with the buffers inside each voice).
 *  - B4S_NGS2_STATS=1: every 10 s, renders, playing voices, and the time spent in the game's
 *    effect callbacks, ATRAC9 decoding and the rest of the mix.
 *  - Razz's A/B switches are named B4S_NGS2_EVENT1_PAUSES, B4S_NGS2_AUTOPLAY_BLOCKS,
 *    B4S_NGS2_PLAY_RESTARTS and B4S_NGS2_NO_LOOP_BLOCKS here.
 *  - B4S, 2026-12-09 (docs/research/bgm-restart-2026-12-09.md): a sampler setup (0x10000000) zeroes the voice's played
 *    counters (GetState numDecodedSamples, decodedDataSize), as on a new voice; the BGM streamer starved for good on a
 *    reused voice without it. B4S_NGS2_SETUP_RESET=off keeps them (the old behaviour).
 *  - B4S, 2026-12-06 (docs/research/thread-budget.md §3): B4S_AUDIO_LEAN=1 (default off) cuts work in the render
 *    with the same output, bit for bit (tools/bench/ngs2_lean_test.c compares every render buffer and voice state):
 *    the render walks the voices that may play (a bit per voice, set where a voice starts) instead of all ~860; a
 *    submixer or mastering voice takes its input buffer as its output (pointers swapped) instead of clearing the
 *    output and copying the input into it; samplers' input buffers (never read) are not cleared; a PCM sampler's
 *    output is cleared only where the sampler wrote nothing; a PCM16 voice at exactly the system rate (step 1.0)
 *    converts whole runs of samples (its interpolation weight is 0: the same values); handle checks
 *    (VoiceControl, GetState, GetStateFlags: thousands a second) read the registry without its lock; the start-time
 *    twin search walks the playing voices only. In the 2026-12-02 battle profile memset and memcpy were 26 % of
 *    AudioOutThread (~21 % of a core), most of it these clears and copies.
 * AudioOut stays ours (runtime_audio.c): this file only fills the buffers the game passes to it. */
#ifndef _GNU_SOURCE /* CMake defines it for pcport */
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "third_party/LibAtrac9/C/src/libatrac9.h"
#include "third_party/LibAtrac9/C/src/decinit.h" /* B4S: b4s_atrac9_init (below) */
#include "third_party/LibAtrac9/C/src/tables.h"

#define ORBIS_OK 0
#define NGS2_INVALID_SYSTEM_HANDLE ((int32_t)0x804A0230)
#define NGS2_INVALID_RACK_HANDLE ((int32_t)0x804A0261)
#define NGS2_INVALID_VOICE_HANDLE ((int32_t)0x804A0300)
#define NGS2_INVALID_OUT_ADDRESS ((int32_t)0x804A0053)
#define NGS2_INVALID_WAVEFORM_DATA ((int32_t)0x804A0240)

/* ---- B4S: logging (B4S_NGS2_LOG) ---- */
static FILE *ngs2_log_file;
static int ngs2_log_state = -1; /* -1 not decided, 0 off, 1 on */
static pthread_mutex_t ngs2_log_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t ngs2_log_t0, ngs2_log_flushed;

static uint64_t ngs2_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
static void ngs2_log_close(void) {
    if (ngs2_log_file) fflush(ngs2_log_file);
}
static int ngs2_logging(void) {
    if (ngs2_log_state >= 0) return ngs2_log_state;
    pthread_mutex_lock(&ngs2_log_lock);
    if (ngs2_log_state < 0) {
        const char *want = getenv("B4S_NGS2_LOG");
        char path[1024] = "";
        if (want && want[0] == '/') {
            snprintf(path, sizeof path, "%s", want);
        } else if (want && want[0] == '1') {
            const char *dir = getenv("B4S_PRIVATE_DIR"); /* GameActivity: the app's own files */
            if (dir && *dir) snprintf(path, sizeof path, "%s/ngs2.log", dir);
        }
        if (path[0]) ngs2_log_file = fopen(path, "w");
        if (ngs2_log_file) {
            setvbuf(ngs2_log_file, NULL, _IOFBF, 1 << 16);
            ngs2_log_t0 = ngs2_now_ns();
            atexit(ngs2_log_close);
            fprintf(stderr, "Ngs2: sound graph log in %s (buffered)\n", path);
        } else if (want && *want) {
            fprintf(stderr, "Ngs2: no sound graph log (B4S_NGS2_LOG=%s, B4S_PRIVATE_DIR unset or not writable)\n", want);
        }
        ngs2_log_state = ngs2_log_file != NULL;
    }
    pthread_mutex_unlock(&ngs2_log_lock);
    return ngs2_log_state;
}
static void ngs2_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ngs2_log(const char *fmt, ...) {
    if (!ngs2_logging()) return;
    char line[768];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    fprintf(ngs2_log_file, "%9.3f %s\n", (double)(ngs2_now_ns() - ngs2_log_t0) / 1e9, line);
}
/* Called outside the graph's lock: the buffer goes to the file at most every 5 s. */
static void ngs2_log_maybe_flush(void) {
    if (ngs2_log_state != 1) return;
    const uint64_t now = ngs2_now_ns();
    if (now - ngs2_log_flushed < 5000000000ull) return;
    ngs2_log_flushed = now;
    fflush(ngs2_log_file);
}

/* ---- B4S: B4S_NGS2_STATS=1, where SystemRender's time goes (stderr, every 10 s) ---- */
static int ngs2_stats_state = -1;
static int ngs2_stats_on(void) {
    if (ngs2_stats_state < 0) { const char *e = getenv("B4S_NGS2_STATS"); ngs2_stats_state = e && e[0] == '1'; }
    return ngs2_stats_state;
}
static uint64_t ngs2_stats_t0, ngs2_stats_renders, ngs2_stats_live, ngs2_stats_voices, ngs2_stats_render_ns;
static uint64_t ngs2_stats_fx_calls, ngs2_stats_fx_ns, ngs2_stats_at9_frames, ngs2_stats_at9_ns;
static uint64_t ngs2_stats_at9_setups, ngs2_stats_at9_library; /* B4S, 2026-12-07: b4s_atrac9_init calls, InitDecoder's */
static void ngs2_stats_add(uint64_t *counter, uint64_t value) { __atomic_fetch_add(counter, value, __ATOMIC_RELAXED); }
static void ngs2_stats_report(void) {
    static pthread_mutex_t report_lock = PTHREAD_MUTEX_INITIALIZER;
    const uint64_t now = ngs2_now_ns();
    if (!ngs2_stats_t0) { ngs2_stats_t0 = now; return; }
    if (now - ngs2_stats_t0 < 10000000000ull || pthread_mutex_trylock(&report_lock)) return;
    const double s = (double)(now - ngs2_stats_t0) / 1e9;
    const uint64_t renders = __atomic_exchange_n(&ngs2_stats_renders, 0, __ATOMIC_RELAXED);
    const uint64_t live = __atomic_exchange_n(&ngs2_stats_live, 0, __ATOMIC_RELAXED);
    const uint64_t voices = __atomic_exchange_n(&ngs2_stats_voices, 0, __ATOMIC_RELAXED);
    const uint64_t render_ns = __atomic_exchange_n(&ngs2_stats_render_ns, 0, __ATOMIC_RELAXED);
    const uint64_t fx_calls = __atomic_exchange_n(&ngs2_stats_fx_calls, 0, __ATOMIC_RELAXED);
    const uint64_t fx_ns = __atomic_exchange_n(&ngs2_stats_fx_ns, 0, __ATOMIC_RELAXED);
    const uint64_t at9_frames = __atomic_exchange_n(&ngs2_stats_at9_frames, 0, __ATOMIC_RELAXED);
    const uint64_t at9_ns = __atomic_exchange_n(&ngs2_stats_at9_ns, 0, __ATOMIC_RELAXED);
    const uint64_t at9_setups = __atomic_exchange_n(&ngs2_stats_at9_setups, 0, __ATOMIC_RELAXED);
    const uint64_t at9_library = __atomic_exchange_n(&ngs2_stats_at9_library, 0, __ATOMIC_RELAXED);
    ngs2_stats_t0 = now;
    pthread_mutex_unlock(&report_lock);
    fprintf(stderr, "Ngs2 stats: %.0f renders/s, %.1f playing voices of %.0f; render %.0f ms/s: game effects %.0f (%.0f calls/s), "
                    "ATRAC9 decode %.0f (%.0f frames/s), the rest %.0f; ATRAC9 decoders set up %.1f/s (%.1f/s by InitDecoder)\n",
            renders / s, renders ? (double)live / renders : 0.0, renders ? (double)voices / renders : 0.0, render_ns / 1e6 / s,
            fx_ns / 1e6 / s, fx_calls / s, at9_ns / 1e6 / s, at9_frames / s,
            ((double)render_ns - (double)fx_ns - (double)at9_ns) / 1e6 / s, at9_setups / s, at9_library / s);
}

/* ---- B4S: guest pointer probe ----
 * A page seen readable once is remembered (guest heap pages stay mapped); others are probed with
 * process_vm_readv, which reports an unmapped page instead of faulting. Large ranges are checked
 * at both ends. */
#define NGS2_PAGE_CACHE 512
static uintptr_t ngs2_pages[NGS2_PAGE_CACHE];
static int ngs2_page_ok(uintptr_t page) {
    const unsigned slot = (unsigned)((page * 0x9e3779b97f4a7c15ull) >> 55) % NGS2_PAGE_CACHE;
    if (__atomic_load_n(&ngs2_pages[slot], __ATOMIC_RELAXED) == page + 1) return 1;
    unsigned char probe;
    if (compat_read_own_memory(&probe, (const void *)(page << 12), 1) != 1) return 0;
    __atomic_store_n(&ngs2_pages[slot], page + 1, __ATOMIC_RELAXED);
    return 1;
}
static int ngs2_readable(const void *p, size_t size) {
    const uintptr_t a = (uintptr_t)p;
    if (!p || a < 0x10000 || a + size < a) return 0;
    const uintptr_t first = a >> 12, last = (a + (size ? size : 1) - 1) >> 12;
    if (!ngs2_page_ok(first)) return 0;
    return last == first || ngs2_page_ok(last);
}

/* ---- Ngs2: a minimal working sound graph ----
 * Racks hold real voices. SystemRender runs, in dependency order, every playing voice:
 *   - sampler (rack 0x1000): PCM (int16/float) and ATRAC9 (LibAtrac9) waveform blocks with
 *     repeats, skip samples, pitch and rate conversion;
 *   - submixer (0x2000, 0x2001): the sum of the voices patched into it, then the game's user FX
 *     callback, which receives the channel buffers (Sengoku Basara 4 mixes its sound there);
 *   - mastering (0x3000): the sum of its inputs, written to the render buffer it names.
 * Each voice output goes to the voices its ports are patched to, scaled by the port volume.
 * Matrices, envelopes, filters, compressors and reverb are accepted and not applied.
 * Parameter layouts follow shadPS4's ngs2*.h; ids were observed in Sengoku Basara 4. */
#define NGS2_MAGIC_SYSTEM 0x4e475331u
#define NGS2_MAGIC_RACK 0x4e475352u
#define NGS2_MAGIC_VOICE 0x4e475356u
#define NGS2_MAX_CHANNELS 8
#define NGS2_MAX_GRAIN 1024
#define NGS2_MAX_PORTS 4
#define NGS2_MAX_MATRICES 8
#define NGS2_MAX_MATRIX_LEVELS 64
#define NGS2_MAX_BLOCKS 64
#define NGS2_RACK_SAMPLER 0x1000
#define NGS2_RACK_MASTERING 0x3000
struct Ngs2Rack;
typedef struct Ngs2Block { uint32_t offset, size, repeats, skip, samples, reserved; uint64_t user; } Ngs2Block;
typedef struct { void *buffer; uint64_t size; uint32_t waveform, channels; } Ngs2RenderBuffer;
typedef struct Ngs2Voice {
    uint32_t magic;
    struct Ngs2Rack *rack;
    uint32_t index, channels;
    int playing, paused;
    int level, done; /* per render (B4S: next to playing, read by every pass) */
    /* routing */
    float port_volume[NGS2_MAX_PORTS];
    struct Ngs2Voice *patch[NGS2_MAX_PORTS];
    int32_t port_matrix[NGS2_MAX_PORTS];
    uint32_t port_dest_input[NGS2_MAX_PORTS];
    float matrix_levels[NGS2_MAX_MATRICES][NGS2_MAX_MATRIX_LEVELS];
    uint32_t matrix_levels_count[NGS2_MAX_MATRICES];
    uint32_t output_buffer; /* mastering: the render buffer it writes */
    /* user FX (submixer) */
    uintptr_t fx, fx_data[3];
    /* sampler */
    uint32_t wave_type, wave_channels, wave_rate, wave_config;
    /* ATRAC9 (0x40): decoder, decoded frame, byte cursor in the block, superframe padding */
    void *at9;
    uint32_t at9_config;
    Atrac9CodecInfo at9_info;
    int16_t at9_pcm[256*NGS2_MAX_CHANNELS];
    int at9_count, at9_pos, at9_frames, at9_primed;
    uint32_t at9_byte, at9_skip, at9_emitted; /* byte cursor in the current block; emitted: samples of this block played */
    uint32_t at9_sf_have, at9_sf_pos;         /* the superframe being gathered / decoded */
    int at9_sf_ready, at9_starved, at9_errors, at9_decoded, at9_retries;
    unsigned char *at9_sf;                    /* staging for one superframe: a superframe may span two blocks */
    float at9_prev[NGS2_MAX_CHANNELS], at9_cur[NGS2_MAX_CHANNELS];
    double at9_phase;
    const unsigned char *wave_data;
    Ngs2Block blocks[NGS2_MAX_BLOCKS];
    const unsigned char *block_data[NGS2_MAX_BLOCKS]; /* each queued block has the data pointer it was submitted with */
    uint8_t block_starts[NGS2_MAX_BLOCKS]; /* streaming: the queued chunk begins a waveform block (flags bit 1 clear) */
    uint32_t block_count, block, repeats_done;
    double position; /* frames into the current block */
    int streaming;   /* waveform blocks flag 1: a ring the game refills; it wraps instead of ending */
    double consumed; /* source frames played since the reset: GetState numDecodedSamples */
    uint64_t consumed_bytes; /* GetState decodedDataSize */
    float pitch;
    uint32_t state_calls; /* GetState calls since creation (a streaming game polls it) */
    int log_starved;      /* last logged starved/refilled state of a streaming voice */
    uint32_t flag_calls;  /* GetStateFlags calls: a voice the game waits on is polled hundreds of times a second */
    int fresh;            /* a new waveform was submitted since the last honoured Play (event 0) */
    uint32_t stream_total; /* ATRAC9 streams: the sample count of the first waveform block (logging) */
    int stream_final;      /* streaming: the last chunk submitted had flags bit 0 clear - nothing follows it */
    int stream_track;      /* ATRAC9 stream: stream_left is valid */
    uint64_t stream_left;  /* samples the current waveform block still has to play */
    int stream_wait;       /* the current waveform block is done; the next one has not been submitted yet */
    int log_pending, log_major; /* B4S_NGS2_LOG */
    int log_setup_state;        /* B4S_NGS2_LOG, 2026-12-09: 1 after a logged setup until new blocks; GetState logs once then */
    /* per-render state */
    float peak_seen; /* log: largest output since the last summary */
    /* B4S: [NGS2_MAX_CHANNELS][NGS2_MAX_GRAIN] each, in the rack's buffer allocation (they made a voice ~70 KB) */
    float (*in)[NGS2_MAX_GRAIN];
    float (*out)[NGS2_MAX_GRAIN];
    uint32_t last_start_ms;
    int spatial_pan_mode; /* 0=normal center, 1=pan left (dual stereo pair 1), 2=pan right (dual stereo pair 2) */
} Ngs2Voice;
typedef struct Ngs2Rack {
    uint32_t magic, id, voice_count;
    uint32_t serial; /* creation order: the three sampler racks all have id 0x1000 */
    struct Ngs2System *system;
    struct Ngs2Rack *next;
    Ngs2Voice *voices;
    /* B4S, 2026-12-06: one bit per voice that may be playing, set wherever a voice starts (ngs2_mark_active) and
     * cleared by a lean render that finds it stopped: every playing voice has its bit. NULL: walk them all. */
    uint64_t *active;
} Ngs2Rack;
typedef struct Ngs2System {
    uint32_t magic, grain, rate;
    pthread_mutex_t lock;
    Ngs2Rack *racks;
    Ngs2Voice **live; /* B4S: the playing voices of the current render, in rack and voice order */
    uint32_t live_cap;
} Ngs2System;

/* B4S: what this file made. Handles from the game are compared against these before anything is
 * read through them. Entries are never removed (destroyed objects keep their memory and lose
 * their magic). */
#define NGS2_MAX_SYSTEMS 8
#define NGS2_MAX_RACKS 128
static pthread_mutex_t registry_lock = PTHREAD_MUTEX_INITIALIZER;
static Ngs2System *registry_systems[NGS2_MAX_SYSTEMS];
static Ngs2Rack *registry_racks[NGS2_MAX_RACKS];
static unsigned registry_system_count, registry_rack_count;

/* B4S, 2026-12-06: B4S_AUDIO_LEAN=1 (see the top), decided once before the first system exists. */
static int ngs2_lean = -1;
static void ngs2_lean_init(void) {
    if (ngs2_lean >= 0) return;
    const char *env = getenv("B4S_AUDIO_LEAN");
    ngs2_lean = env && env[0] == '1';
    if (ngs2_lean)
        fprintf(stderr, "Ngs2: B4S_AUDIO_LEAN=1: the render walks the playing voices, swaps submix buffers instead of "
                        "copying, clears only unwritten sampler output, converts PCM16 at the system rate in runs; "
                        "handle checks without the registry lock (same output)\n");
}
/* The registry only grows: an entry is stored before its count is published (release), so a lean lookup reads
 * the count (acquire) and the entries below it without the lock. */
static unsigned registry_count(const unsigned *count) {
    return ngs2_lean == 1 ? __atomic_load_n(count, __ATOMIC_ACQUIRE) : *count;
}
static Ngs2System *as_system(void *h) {
    Ngs2System *found = NULL;
    const int locked = ngs2_lean != 1;
    if (locked) pthread_mutex_lock(&registry_lock);
    const unsigned count = registry_count(&registry_system_count);
    for (unsigned i = 0; i < count; ++i)
        if (registry_systems[i] == h) { found = h; break; }
    if (locked) pthread_mutex_unlock(&registry_lock);
    return found && found->magic == NGS2_MAGIC_SYSTEM ? found : NULL;
}
static Ngs2Rack *as_rack(void *h) {
    Ngs2Rack *found = NULL;
    const int locked = ngs2_lean != 1;
    if (locked) pthread_mutex_lock(&registry_lock);
    const unsigned count = registry_count(&registry_rack_count);
    for (unsigned i = 0; i < count; ++i)
        if (registry_racks[i] == h) { found = h; break; }
    if (locked) pthread_mutex_unlock(&registry_lock);
    return found && found->magic == NGS2_MAGIC_RACK ? found : NULL;
}
static Ngs2Voice *as_voice(uintptr_t h) {
    Ngs2Voice *found = NULL;
    const int locked = ngs2_lean != 1;
    if (locked) pthread_mutex_lock(&registry_lock);
    const unsigned count = registry_count(&registry_rack_count);
    for (unsigned i = 0; i < count; ++i) {
        const Ngs2Rack *r = registry_racks[i];
        const uintptr_t base = (uintptr_t)r->voices, end = base + (uintptr_t)r->voice_count * sizeof(Ngs2Voice);
        if (h >= base && h < end && (h - base) % sizeof(Ngs2Voice) == 0) { found = (Ngs2Voice *)h; break; }
    }
    if (locked) pthread_mutex_unlock(&registry_lock);
    return found && found->magic == NGS2_MAGIC_VOICE ? found : NULL;
}
/* B4S, 2026-12-06: a voice starts (playing=1): its rack's bit (the system lock is held). */
static void ngs2_mark_active(Ngs2Voice *v) {
    Ngs2Rack *r = v->rack;
    if (r && r->active) r->active[v->index >> 6] |= 1ull << (v->index & 63);
}

/* ---- B4S_NGS2_LOG helpers ---- */
static int ngs2_measure; /* peaks are tracked while logging */
static uint32_t ngs2_buffer_count;
static unsigned ngs2_starts, ngs2_major_starts, ngs2_minor_starts;
static uint32_t ngs2_total_bytes(const Ngs2Voice *v) { uint32_t n=0; for (uint32_t i=0;i<v->block_count;++i) n+=v->blocks[i].size; return n; }
static const char *ngs2_wave_name(uint32_t type) {
    switch (type) { case 0x12: return "pcm16"; case 0x13: return "float"; case 0x40: return "atrac9"; case 0: return "none"; default: return "other"; }
}
/* Long sounds (music, dialogue) are logged individually; short effects only as counts. */
static int ngs2_is_major(const Ngs2Voice *v) {
    if (v->rack->id!=NGS2_RACK_SAMPLER) return 0;
    if (v->streaming) return 1;
    if (v->wave_type!=0x12 && v->wave_type!=0x13 && v->wave_type!=0x40) return 1;
    return ngs2_total_bytes(v)>=(v->wave_type==0x40 ? 24576u : 131072u);
}
static void ngs2_describe(const Ngs2Voice *v, char *out, size_t size) {
    int n=snprintf(out,size,"type=%#x(%s) channels=%u rate=%u config=%#x blocks=%u bytes=%u streaming=%d pitch=%.3f data=%p",
                   v->wave_type,ngs2_wave_name(v->wave_type),v->wave_channels,v->wave_rate,v->wave_config,v->block_count,
                   ngs2_total_bytes(v),v->streaming,v->pitch,(const void *)v->wave_data);
    for (int p=0;p<NGS2_MAX_PORTS && n>0 && (size_t)n<size;++p) {
        if (v->patch[p]) {
            if (v->port_matrix[p] >= 0)
                n+=snprintf(out+n,size-(size_t)n," p%d->%#x/%u@%.2f(m%d)",p,v->patch[p]->rack->id,v->patch[p]->index,v->port_volume[p],v->port_matrix[p]);
            else
                n+=snprintf(out+n,size-(size_t)n," p%d->%#x/%u@%.2f",p,v->patch[p]->rack->id,v->patch[p]->index,v->port_volume[p]);
        }
    }
}
/* Whether the voice's sound can reach a playing mastering voice that writes a render buffer. */
static int ngs2_routed(const Ngs2Voice *v, int depth) {
    if (depth>8) return 0;
    if (v->rack->id==NGS2_RACK_MASTERING) return v->playing && v->output_buffer<ngs2_buffer_count;
    for (int p=0;p<NGS2_MAX_PORTS;++p) {
        const Ngs2Voice *d=v->patch[p];
        if (d && d->playing && fabsf(v->port_volume[p])>1e-6f && ngs2_routed(d,depth+1)) return 1;
    }
    return 0;
}
static double ngs2_played_ms(const Ngs2Voice *v) { return v->consumed*1000.0/(v->wave_rate ? (double)v->wave_rate : 48000.0); }

static void ngs2_log_start(Ngs2Voice *v) {
    v->log_pending=0;
    v->log_major=ngs2_is_major(v);
    ++ngs2_starts; if (v->log_major) ++ngs2_major_starts; else ++ngs2_minor_starts;

    /* Global Dual-Voice Stereo Panning / Deduplication:
       Capcom MT Framework generates pseudo-stereo voices by spawning twin mono voices
       with identical audio data pointers at the exact same millisecond. In HLE, route
       pair 1 to Left-biased and pair 2 to Right-biased, or mute identical clone to prevent flanging / echo. */
    v->spatial_pan_mode = 0;
    struct timespec now_ts; clock_gettime(CLOCK_MONOTONIC, &now_ts);
    uint32_t now_ms = (uint32_t)((uint64_t)now_ts.tv_sec * 1000u + (uint64_t)now_ts.tv_nsec / 1000000u);
    v->last_start_ms = now_ms;

    if (v->channels == 1 && v->rack && v->rack->id == NGS2_RACK_SAMPLER) {
        /* B4S_AUDIO_LEAN: only voices with their bit set can be playing; the first match in voice order is the
         * same one. */
        const uint64_t *active = ngs2_lean == 1 ? v->rack->active : NULL;
        for (uint32_t other_i = 0; other_i < v->rack->voice_count; ++other_i) {
            if (active && !(active[other_i >> 6] >> (other_i & 63) & 1)) {
                if (!active[other_i >> 6]) other_i |= 63; /* a word without bits: the next one */
                continue;
            }
            Ngs2Voice *other = &v->rack->voices[other_i];
            if (other != v && other->playing && other->channels == 1 &&
                other->wave_data == v->wave_data && other->wave_data != NULL &&
                (now_ms - other->last_start_ms) <= 50u) {
                /* Found active twin mono voice launched simultaneously */
                if (other->spatial_pan_mode == 0 || other->spatial_pan_mode == 1) {
                    other->spatial_pan_mode = 1; /* Pan Left */
                    v->spatial_pan_mode = 2;     /* Pan Right */
                }
                break;
            }
        }
    }

    if (!ngs2_logging() || v->rack->id!=NGS2_RACK_SAMPLER) return;
    if (!v->log_major && ngs2_starts>300) return; /* the first effects show what is used; the rest is counted */
    char what[400]; ngs2_describe(v,what,sizeof what);
    ngs2_log("ngs2.start rack=%#x/%u voice=%u major=%d %s",v->rack->id,v->rack->serial,v->index,v->log_major,what);
}
static void ngs2_log_end(Ngs2Voice *v) {
    ngs2_log("ngs2.end rack=%#x/%u voice=%u reason=finished played_ms=%.0f",v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v));
    v->log_major=0;
}
/* Every ~2 s: what plays, how loud the mix is, which long sounds have no route to the output. */
static void ngs2_log_summary(Ngs2System *s) {
    static uint64_t last_ms; static int last_playing; static unsigned windows;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    uint64_t ms=(uint64_t)t.tv_sec*1000u+(uint64_t)t.tv_nsec/1000000u;
    if (last_ms && ms-last_ms<2000) return;
    last_ms=ms;
    pthread_mutex_lock(&s->lock);
    int playing=0, sampler=0, submix=0, master=0, lines=0;
    float master_peak=0.0f;
    for (Ngs2Rack *r=s->racks; r; r=r->next)
        for (uint32_t i=0;i<r->voice_count;++i) {
            const Ngs2Voice *v=&r->voices[i];
            if (!v->playing) continue;
            ++playing;
            if (r->id==NGS2_RACK_SAMPLER) ++sampler; else if (r->id==NGS2_RACK_MASTERING) { ++master; if (v->peak_seen>master_peak) master_peak=v->peak_seen; } else ++submix;
        }
    if (playing || last_playing) {
        ngs2_log("ngs2.summary window=%u playing=%d sampler=%d submix=%d master=%d master_peak=%.4f starts=%u major=%u minor=%u",
                 ++windows,playing,sampler,submix,master,master_peak,ngs2_starts,ngs2_major_starts,ngs2_minor_starts);
        for (Ngs2Rack *r=s->racks; r; r=r->next)
            for (uint32_t i=0;i<r->voice_count && lines<24;++i) {
                const Ngs2Voice *v=&r->voices[i];
                if (!v->playing || r->id!=NGS2_RACK_SAMPLER) continue;
                int routed=ngs2_routed(v,0);
                if (!v->log_major && routed) continue;
                ++lines;
                ngs2_log("ngs2.voice rack=%#x/%u voice=%u routed=%d paused=%d type=%s peak=%.4f played_ms=%.0f state_calls=%u streaming=%d queued=%u flag_calls=%u",
                         r->id,r->serial,v->index,routed,v->paused,ngs2_wave_name(v->wave_type),v->peak_seen,ngs2_played_ms(v),v->state_calls,v->streaming,v->block_count,v->flag_calls);
            }
    }
    last_playing=playing;
    for (Ngs2Rack *r=s->racks; r; r=r->next)
        for (uint32_t i=0;i<r->voice_count;++i) r->voices[i].peak_seen=0.0f;
    pthread_mutex_unlock(&s->lock);
}
static ABI int32_t ngs2_system_create(const unsigned char *option, const void *allocator, void **out) {
    (void)allocator;
    ngs2_lean_init(); /* B4S */
    if (!out || !ngs2_readable(out, sizeof *out)) return NGS2_INVALID_OUT_ADDRESS;
    Ngs2System *s=calloc(1,sizeof *s);
    if (!s) return NGS2_INVALID_SYSTEM_HANDLE;
    s->magic=NGS2_MAGIC_SYSTEM; s->grain=256; s->rate=48000;
    if (option && ngs2_readable(option,40)) { /* OrbisNgs2SystemOption: size, name[16], flags, maxGrain, numGrain @32, rate @36 */
        uint32_t grain, rate; memcpy(&grain,option+32,4); memcpy(&rate,option+36,4);
        if (grain && grain<=NGS2_MAX_GRAIN) s->grain=grain;
        if (rate) s->rate=rate;
    }
    /* Recursive: a user FX callback run by SystemRender may itself call VoiceControl. */
    pthread_mutexattr_t attr; pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr,PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&s->lock,&attr); pthread_mutexattr_destroy(&attr);
    pthread_mutex_lock(&registry_lock);
    if (registry_system_count<NGS2_MAX_SYSTEMS) { /* B4S: the entry, then its count (lean lookups read without the lock) */
        registry_systems[registry_system_count]=s;
        __atomic_store_n(&registry_system_count,registry_system_count+1,__ATOMIC_RELEASE);
    }
    else { pthread_mutex_unlock(&registry_lock); free(s); return NGS2_INVALID_SYSTEM_HANDLE; }
    pthread_mutex_unlock(&registry_lock);
    *out=s;
    static int seen;
    if (!seen++) fprintf(stderr,"Ngs2: sound graph (B4S_NGS2=graph: sampler PCM/ATRAC9, submixer user FX, mastering; no effects)\n");
    ngs2_measure=ngs2_logging();
    ngs2_log("ngs2.system grain=%u rate=%u",s->grain,s->rate);
    return ORBIS_OK;
}
static ABI int32_t ngs2_system_destroy(void *handle, void *buffer_info) {
    Ngs2System *s=as_system(handle);
    if (!s) return NGS2_INVALID_SYSTEM_HANDLE;
    if (buffer_info && ngs2_readable(buffer_info,64)) memset(buffer_info,0,64); /* OrbisNgs2ContextBufferInfo: nothing to free */
    pthread_mutex_lock(&s->lock);
    /* B4S: racks keep their memory (the registry may still be asked about their handles). */
    for (Ngs2Rack *r=s->racks; r; r=r->next) {
        r->magic=0;
        for (uint32_t i=0;i<r->voice_count;++i) {
            r->voices[i].magic=0;
            if (r->voices[i].at9) { Atrac9ReleaseHandle(r->voices[i].at9); r->voices[i].at9=NULL; }
        }
    }
    s->racks=NULL; s->magic=0;
    pthread_mutex_unlock(&s->lock);
    ngs2_log_maybe_flush();
    return ORBIS_OK; /* the system itself stays allocated: a late call finds a dead magic */
}
static ABI int32_t ngs2_rack_create(void *system, uint32_t rack_id, const unsigned char *option, const void *allocator, void **out) {
    (void)allocator;
    Ngs2System *s=as_system(system);
    if (!s) return NGS2_INVALID_SYSTEM_HANDLE;
    if (!out || !ngs2_readable(out, sizeof *out)) return NGS2_INVALID_OUT_ADDRESS;
    uint32_t voices=1;
    if (option && ngs2_readable(option,36)) { memcpy(&voices,option+8+16+4+4,4); if (!voices) voices=1; } /* size, name[16], flags, grain, maxVoices */
    if (voices>4096) voices=4096;
    Ngs2Rack *r=calloc(1,sizeof *r);
    Ngs2Voice *v=r ? calloc(voices,sizeof *v) : NULL;
    /* B4S: every voice's in and out buffers, one block per rack (untouched pages stay unallocated) */
    float (*buffers)[NGS2_MAX_GRAIN]=v ? calloc((size_t)voices*2*NGS2_MAX_CHANNELS,sizeof *buffers) : NULL;
    if (!buffers) { free(v); free(r); return NGS2_INVALID_RACK_HANDLE; }
    r->active=calloc((voices+63)/64,sizeof *r->active); /* B4S: may be NULL (then every voice is walked) */
    static uint32_t rack_serial;
    r->magic=NGS2_MAGIC_RACK; r->id=rack_id; r->voice_count=voices; r->system=s; r->voices=v; r->serial=++rack_serial;
    uint32_t master_index=0;
    if (rack_id==NGS2_RACK_MASTERING) {
        pthread_mutex_lock(&s->lock);
        for (Ngs2Rack *cur=s->racks; cur; cur=cur->next)
            if (cur->id==NGS2_RACK_MASTERING) ++master_index;
        pthread_mutex_unlock(&s->lock);
    }
    for (uint32_t i=0;i<voices;++i) {
        v[i].magic=NGS2_MAGIC_VOICE; v[i].rack=r; v[i].index=i; v[i].pitch=1.0f;
        v[i].in=buffers+(size_t)i*2*NGS2_MAX_CHANNELS; v[i].out=v[i].in+NGS2_MAX_CHANNELS;
        v[i].channels=rack_id==NGS2_RACK_SAMPLER ? 2 : NGS2_MAX_CHANNELS;
        v[i].output_buffer=rack_id==NGS2_RACK_MASTERING ? master_index : 0;
        for (int p=0;p<NGS2_MAX_PORTS;++p) {
            v[i].port_volume[p]=1.0f;
            v[i].port_matrix[p]=-1;
            v[i].port_dest_input[p]=0;
        }
    }
    pthread_mutex_lock(&registry_lock);
    if (registry_rack_count>=NGS2_MAX_RACKS) {
        pthread_mutex_unlock(&registry_lock);
        free(r->active); free(buffers); free(v); free(r);
        return NGS2_INVALID_RACK_HANDLE;
    }
    registry_racks[registry_rack_count]=r; /* B4S: the entry, then its count (lean lookups read without the lock) */
    __atomic_store_n(&registry_rack_count,registry_rack_count+1,__ATOMIC_RELEASE);
    pthread_mutex_unlock(&registry_lock);
    pthread_mutex_lock(&s->lock);
    Ngs2Rack **tail=&s->racks; while (*tail) tail=&(*tail)->next; *tail=r; /* creation order */
    pthread_mutex_unlock(&s->lock);
    ngs2_log("ngs2.rack id=%#x serial=%u voices=%u (%.1f MiB)",rack_id,r->serial,voices,
             (double)voices*(sizeof *v+2*NGS2_MAX_CHANNELS*sizeof *buffers)/1048576.0);
    *out=r;
    return ORBIS_OK;
}
static ABI int32_t ngs2_rack_destroy(void *handle, void *buffer_info) {
    Ngs2Rack *r=as_rack(handle);
    if (!r) return NGS2_INVALID_RACK_HANDLE;
    if (buffer_info && ngs2_readable(buffer_info,64)) memset(buffer_info,0,64);
    Ngs2System *s=r->system;
    pthread_mutex_lock(&s->lock);
    for (Ngs2Rack **p=&s->racks; *p; p=&(*p)->next) if (*p==r) { *p=r->next; break; }
    /* Voices of other racks patched into this one lose that route. */
    for (Ngs2Rack *o=s->racks; o; o=o->next)
        for (uint32_t i=0;i<o->voice_count;++i)
            for (int p=0;p<NGS2_MAX_PORTS;++p)
                if (o->voices[i].patch[p] && o->voices[i].patch[p]->rack==r) o->voices[i].patch[p]=NULL;
    r->magic=0;
    for (uint32_t i=0;i<r->voice_count;++i) {
        r->voices[i].magic=0;
        if (r->voices[i].at9) { Atrac9ReleaseHandle(r->voices[i].at9); r->voices[i].at9=NULL; }
    }
    pthread_mutex_unlock(&s->lock);
    /* Memory is kept: a handle the game still holds then fails the magic check instead of
     * touching freed memory. Racks are created a few times per session. */
    return ORBIS_OK;
}
static ABI int32_t ngs2_rack_voice(void *rack, uint32_t index, uintptr_t *out) {
    Ngs2Rack *r=as_rack(rack);
    if (!r) return NGS2_INVALID_RACK_HANDLE;
    if (!out || !ngs2_readable(out,sizeof *out)) return NGS2_INVALID_OUT_ADDRESS;
    if (index>=r->voice_count) return NGS2_INVALID_VOICE_HANDLE;
    *out=(uintptr_t)&r->voices[index];
    return ORBIS_OK;
}
/* ---- B4S, 2026-12-07: LibAtrac9 decoders without rebuilding the library's tables ----
 * LibAtrac9's InitDecoder (decinit.c; krixsan's copy @ 9fa72fd, read-only here) sets up the handle, then rebuilds
 * global tables that do not depend on it: the IMDCT sine/cosine and shuffle tables of all nine sizes (1,022 sin and
 * cos), the windows of the stream's frame size, every Huffman lookup table and the gradient curves. A decoder is made
 * for every ATRAC9 voice start, stream block and waveform probe here (and per AJM instance reset), so that ran many
 * times a second on AudioOutThread and the game's threads, rewriting tables other threads were decoding with (with
 * the same values). b4s_atrac9_init calls InitDecoder the first time a frame size (64/128/256 samples) is seen, which
 * builds the tables; afterwards it does only InitDecoder's per-handle part: InitConfigData, ReadConfigData and
 * InitFrame/InitBlock/InitChannel copied from decinit.c (MIT, Copyright (c) 2018 Alex Barney), the same fields with
 * the same values. A config InitDecoder would refuse or read out of bounds (header, validation bit, channel config
 * 6-7) still goes to InitDecoder. tools/bench/atrac9_init_test.c compares both, byte for byte, over the configs.
 * B4S_AT9_INIT=full: InitDecoder every time, as before. */
static int at9_init_full = -1;
static unsigned at9_tables_built; /* bit (frame samples power - 6): InitDecoder has built the tables for it */
int b4s_atrac9_init(void *handle, unsigned char *config) {
    if (at9_init_full < 0) { const char *e = getenv("B4S_AT9_INIT"); at9_init_full = e && !strcmp(e, "full"); }
    const unsigned rate_index = config[1] >> 4, channel_index = (config[1] >> 1) & 7;
    const int power = SamplingRateIndexToFrameSamplesPower[rate_index]; /* 6..8 */
    const unsigned bit = 1u << (power - 6);
    if (at9_init_full || config[0] != 0xFE || (config[1] & 1) || channel_index >= 6 ||
        !(__atomic_load_n(&at9_tables_built, __ATOMIC_ACQUIRE) & bit)) {
        if (ngs2_stats_state == 1) { ngs2_stats_add(&ngs2_stats_at9_setups, 1); ngs2_stats_add(&ngs2_stats_at9_library, 1); }
        const int rc = Atrac9InitDecoder(handle, config);
        if (rc == ERR_SUCCESS) __atomic_fetch_or(&at9_tables_built, bit, __ATOMIC_RELEASE);
        return rc;
    }
    if (ngs2_stats_state == 1) ngs2_stats_add(&ngs2_stats_at9_setups, 1); /* B4S_NGS2_STATS */
    Atrac9Handle *h = handle;
    ConfigData *c = &h->Config; /* InitConfigData, ReadConfigData (the bit reader's fields, MSB first) */
    memcpy(c->ConfigData, config, CONFIG_DATA_SIZE);
    c->SampleRateIndex = (int)rate_index;
    c->ChannelConfigIndex = (int)channel_index;
    c->FrameBytes = (config[2] << 3 | config[3] >> 5) + 1;
    c->SuperframeIndex = (config[3] >> 3) & 3;
    c->FramesPerSuperframe = 1 << c->SuperframeIndex;
    c->SuperframeBytes = c->FrameBytes << c->SuperframeIndex;
    c->ChannelConfig = ChannelConfigs[c->ChannelConfigIndex];
    c->ChannelCount = c->ChannelConfig.ChannelCount;
    c->SampleRate = SampleRates[c->SampleRateIndex];
    c->HighSampleRate = c->SampleRateIndex > 7;
    c->FrameSamplesPower = power;
    c->FrameSamples = 1 << power;
    c->SuperframeSamples = c->FrameSamples * c->FramesPerSuperframe;
    Frame *frame = &h->Frame; /* InitFrame, InitBlock, InitChannel */
    frame->Config = c;
    int channel_num = 0;
    for (int i = 0; i < c->ChannelConfig.BlockCount; ++i) {
        Block *block = &frame->Blocks[i];
        block->Frame = frame;
        block->BlockIndex = i;
        block->Config = c;
        block->BlockType = (BlockType)c->ChannelConfig.Types[i];
        block->ChannelCount = block->BlockType == Mono || block->BlockType == LFE ? 1 : block->BlockType == Stereo ? 2 : 0;
        for (int k = 0; k < block->ChannelCount; ++k) {
            Channel *channel = &block->Channels[k];
            channel->Block = block;
            channel->Frame = frame;
            channel->Config = c;
            channel->ChannelIndex = k;
            channel->Mdct.Bits = power;
            frame->Channels[channel_num++] = channel;
        }
    }
    h->Wlength = 16; /* Atrac9InitDecoder's */
    h->Initialized = 1;
    return ERR_SUCCESS;
}

/* ---- ATRAC9 sampler voices (LibAtrac9, as AJM uses) ---- */
/* A streaming voice drops the block it finished; the next queued one becomes the current block. */
static void ngs2_pop_block(Ngs2Voice *v) {
    if (!v->block_count) return;
    memmove(&v->blocks[0],&v->blocks[1],(v->block_count-1)*sizeof(Ngs2Block));
    memmove(&v->block_data[0],&v->block_data[1],(v->block_count-1)*sizeof(v->block_data[0]));
    memmove(&v->block_starts[0],&v->block_starts[1],(v->block_count-1)*sizeof(v->block_starts[0]));
    --v->block_count; v->block=0;
}
/* A streaming ATRAC9 voice plays its waveform in blocks. The game cuts a block into chunks for its ring: the first chunk of
 * a block has flags bit 1 clear, the others set; bit 0 says whether anything follows. A waveform with a loop point is a
 * block up to the end of the loop followed by the loop body with an infinite repeat count, which the game submits again and
 * again - each pass starts a superframe early and drops the lead-in with its skip. The decoder therefore has to stop a block
 * after exactly its sample count, leave the rest of its chunks, and start the next block with a fresh decoder. */
static void ngs2_stream_begin(Ngs2Voice *v) {
    v->stream_wait=0;
    v->stream_track=(v->streaming && v->wave_type==0x40 && v->block_count && v->blocks[0].samples) ? 1 : 0;
    v->stream_left=v->stream_track ? v->blocks[0].samples : 0;
}
static void ngs2_at9_restart(Ngs2Voice *v) {
    if (v->at9) { Atrac9ReleaseHandle(v->at9); v->at9=NULL; }
    v->at9_config=0;
    v->at9_count=v->at9_pos=v->at9_frames=v->at9_primed=0; v->at9_emitted=0;
    v->at9_byte=0; v->at9_sf_have=v->at9_sf_pos=0; v->at9_sf_ready=v->at9_starved=v->at9_errors=0; v->at9_phase=0;
    v->at9_decoded=v->at9_retries=0;
    v->at9_skip=v->block_count ? v->blocks[0].skip : 0;
    ngs2_stream_begin(v);
}
/* The ATRAC9 configuration: the setup's configData, else the RIFF "fmt " the data begins with. */
static uint32_t ngs2_at9_config(const Ngs2Voice *v) {
    if (v->wave_config) return v->wave_config;
    const unsigned char *d=v->wave_data;
    if (!ngs2_readable(d,12) || memcmp(d,"RIFF",4) || memcmp(d+8,"WAVE",4)) return 0;
    for (uint32_t pos=12; pos<4096;) {
        if (!ngs2_readable(d+pos,8)) return 0;
        uint32_t length; memcpy(&length,d+pos+4,4);
        if (!memcmp(d+pos,"fmt ",4) && length>=52) {
            uint32_t config;
            if (!ngs2_readable(d+pos+8+44,4)) return 0;
            memcpy(&config,d+pos+8+44,4); return config;
        }
        if (!memcmp(d+pos,"data",4)) break;
        pos+=8+length+(length&1);
    }
    return 0;
}
static int ngs2_at9_open(Ngs2Voice *v) {
    uint32_t config=ngs2_at9_config(v);
    if (v->at9 && v->at9_config==config) return 1;
    if (v->at9) { Atrac9ReleaseHandle(v->at9); v->at9=NULL; }
    v->at9_config=0;
    if (!config) {
        static int reported; const unsigned char *d=v->wave_data;
        if (reported++<30 && d && ngs2_readable(d,4)) ngs2_log("ngs2.at9_no_config rack=%#x/%u voice=%u data=%p head=%02x%02x%02x%02x",v->rack->id,v->rack->serial,v->index,(const void *)d,d[0],d[1],d[2],d[3]);
        return 0;
    }
    v->at9=Atrac9GetHandle();
    int init_rc=0;
    if (!v->at9 || (init_rc=b4s_atrac9_init(v->at9,(unsigned char *)&config))) {
        ngs2_log("ngs2.at9_init_failed rack=%#x/%u voice=%u config=%#x rc=%d",v->rack->id,v->rack->serial,v->index,config,init_rc);
        if (v->at9) Atrac9ReleaseHandle(v->at9);
        v->at9=NULL; v->wave_type=0; /* undecodable: the voice stays silent */
        return 0;
    }
    v->at9_config=config;
    Atrac9GetCodecInfo(v->at9,&v->at9_info);
    if (v->at9_info.channels<1 || v->at9_info.channels>NGS2_MAX_CHANNELS || v->at9_info.frameSamples>256 ||
        v->at9_info.superframeSize<=0 || v->at9_info.superframeSize>8192 || (!v->at9_sf && !(v->at9_sf=calloc(1,8192+16384)))) { /* zeroed room after a superframe: the bit reader looks ahead */
        Atrac9ReleaseHandle(v->at9); v->at9=NULL; v->wave_type=0; return 0;
    }
    v->wave_channels=(uint32_t)v->at9_info.channels;
    return 1;
}
/* Gathers the next superframe into at9_sf. 1: ready; 0: the waveform ended; -1: a streaming voice has no more
 * data yet (the game submits blocks as it refills its ring, and a superframe may start in one block and end in
 * the next). A block that is not streaming ends after its sample count, repeats, then moves to the next block. */
static int ngs2_at9_fetch(Ngs2Voice *v) {
    const uint32_t need=(uint32_t)v->at9_info.superframeSize;
    for (int guard=0; guard<64; ++guard) {
        if (v->at9_sf_have>=need) return 1;
        if (v->block>=v->block_count) return v->streaming ? -1 : 0;
        const Ngs2Block *blk=&v->blocks[v->block];
        int spent=v->at9_byte>=blk->size || (!v->streaming && blk->samples && v->at9_emitted>=blk->samples);
        if (spent) {
            if (v->streaming) { ngs2_pop_block(v); v->at9_byte=0; continue; }
            if (v->at9_sf_have && v->at9_byte>=blk->size) { /* the last superframe is short: pad it */
                memset(v->at9_sf+v->at9_sf_have,0,need-v->at9_sf_have); v->at9_sf_have=need; return 1;
            }
            v->at9_sf_have=0; v->at9_byte=0; v->at9_emitted=0;
            if (blk->repeats==0xffffffffu || v->repeats_done<blk->repeats) { ++v->repeats_done; v->at9_skip=blk->skip; continue; }
            v->repeats_done=0;
            if (++v->block>=v->block_count) return 0;
            v->at9_skip=v->blocks[v->block].skip;
            continue;
        }
        const unsigned char *data=v->block_data[v->block];
        if (!data) return v->streaming ? -1 : 0;
        uint32_t take=need-v->at9_sf_have, avail=blk->size-v->at9_byte;
        if (take>avail) take=avail;
        memcpy(v->at9_sf+v->at9_sf_have,data+blk->offset+v->at9_byte,take);
        v->at9_sf_have+=take; v->at9_byte+=take;
    }
    return v->streaming ? -1 : 0;
}
/* Decodes the next frame; 0 at the end of the waveform or while a streaming voice waits (at9_starved). */
static int ngs2_at9_decode(Ngs2Voice *v) {
    const uint32_t superframe=(uint32_t)v->at9_info.superframeSize;
    v->at9_starved=0;
    for (int guard=0; guard<64; ++guard) {
        if (!v->at9_sf_ready) {
            int ready=ngs2_at9_fetch(v);
            if (ready<=0) { v->at9_starved=ready<0; return 0; }
            v->at9_sf_ready=1; v->at9_sf_pos=0; v->at9_frames=0;
            v->consumed_bytes+=superframe; /* copied out: the game may refill these bytes now */
        }
        int used=0;
        const uint64_t t0=ngs2_stats_state==1 ? ngs2_now_ns() : 0;
        int decode_rc=Atrac9Decode(v->at9,v->at9_sf+v->at9_sf_pos,v->at9_pcm,&used);
        if (t0) { ngs2_stats_add(&ngs2_stats_at9_ns,ngs2_now_ns()-t0); ngs2_stats_add(&ngs2_stats_at9_frames,1); }
        if ((decode_rc || used<=0) && v->streaming) {
            /* Streaming ring buffer refill: waiting for game to supply more data or advance buffer. */
            static int reported;
            if (++v->at9_retries==1 && reported++<40) {
                const unsigned char *sf=v->at9_sf+v->at9_sf_pos;
                ngs2_log("ngs2.at9_waiting_for_data rack=%#x/%u voice=%u rc=%d sf_pos=%u head=%02x%02x%02x%02x%02x%02x%02x%02x data=%p blk_off=%u blk_sz=%u at9_byte=%u",
                         v->rack->id,v->rack->serial,v->index,decode_rc,v->at9_sf_pos,sf[0],sf[1],sf[2],sf[3],sf[4],sf[5],sf[6],sf[7],
                         (const void *)v->block_data[v->block],v->blocks[v->block].offset,v->blocks[v->block].size,v->at9_byte);
            }
            if (v->at9_retries>60 && v->block_count) {
                /* A third of a second without a decodable superframe. Only the first chunk of a waveform block is known to start
                   on a superframe boundary: leave the chunks in front of the next block start (they count as consumed, the game
                   refills its ring from that), reset the decoder and begin again there.
                   If no block start is in the queue, do NOT discard continuation chunks (flags & 2 != 0) of a looping stream;
                   doing so flushes the game's valid refill chunks and permanently kills the stream. */
                static int resynced;
                uint32_t dropped=0;
                int has_start=0;
                for (uint32_t i=0; i<v->block_count; ++i) if (v->block_starts[i]) { has_start=1; break; }
                if (has_start) {
                    while (v->block_count && !v->block_starts[0]) { v->consumed_bytes+=v->blocks[0].size; ngs2_pop_block(v); ++dropped; }
                }
                if (resynced++<40) ngs2_log("ngs2.resync rack=%#x/%u voice=%u dropped_chunks=%u queued=%u",v->rack->id,v->rack->serial,v->index,dropped,v->block_count);
                v->at9_sf_have=0; v->at9_sf_pos=0; v->at9_sf_ready=0; v->at9_byte=0;
                ngs2_at9_restart(v);
                if (!v->block_count) { v->stream_wait=1; v->stream_track=1; }
                v->at9_starved=1;
                return 0;
            }
            if (!v->at9_decoded && v->at9) { Atrac9ReleaseHandle(v->at9); v->at9=NULL; }
            v->at9_byte=0; v->at9_sf_have=0; v->at9_sf_ready=0; v->at9_frames=0;
            if (!v->at9_decoded) v->consumed_bytes-=superframe;
            v->at9_starved=1;
            return 0;
        }
        if (decode_rc || used<=0) { /* a damaged superframe is dropped, a run of them ends the voice */
            static int reported;
            if (reported++<40) ngs2_log("ngs2.at9_decode_failed rack=%#x/%u voice=%u rc=%d used=%d sf_pos=%u block=%u/%u",
                                        v->rack->id,v->rack->serial,v->index,decode_rc,used,v->at9_sf_pos,v->block,v->block_count);
            v->at9_sf_ready=0; v->at9_sf_have=0;
            if (++v->at9_errors>=16) return 0;
            continue;
        }
        v->at9_errors=0; ++v->at9_decoded; v->at9_retries=0;
        v->at9_sf_pos+=(uint32_t)used;
        if (++v->at9_frames>=v->at9_info.framesInSuperframe || v->at9_sf_pos>=superframe) { v->at9_sf_ready=0; v->at9_sf_have=0; }
        v->at9_count=v->at9_info.frameSamples; v->at9_pos=0;
        if (v->at9_skip) {
            uint32_t n=v->at9_skip<(uint32_t)v->at9_count ? v->at9_skip : (uint32_t)v->at9_count;
            v->at9_pos=(int)n; v->at9_skip-=n;
            if (v->at9_pos>=v->at9_count) continue;
        }
        return 1;
    }
    return 0;
}
/* The next waveform block of a stream, once the game has submitted its first chunk. */
static int ngs2_stream_resume(Ngs2Voice *v) {
    if (!v->stream_wait) return 1;
    while (v->block_count && !v->block_starts[0]) {
        /* Discard leftover continuation chunks from previous stream pass */
        v->consumed_bytes += v->blocks[0].size;
        ngs2_pop_block(v);
    }
    if (!v->block_count) { v->at9_starved=1; return 0; }
    v->stream_left=v->blocks[0].samples; v->at9_skip=v->blocks[0].skip; v->stream_wait=0;
    if (!v->stream_left) v->stream_track=0;
    return 1;
}
/* The current block has played its samples: drop what is left of its chunks (they count as consumed, the game refills its
 * ring from that), reset the decoder, and begin the next block. */
static void ngs2_stream_advance(Ngs2Voice *v) {
    static int reported;
    uint32_t dropped=0;
    if (v->block_count) {
        const Ngs2Block *head=&v->blocks[0];
        if (v->at9_byte<head->size) v->consumed_bytes+=head->size-v->at9_byte;
        ngs2_pop_block(v);
    }
    while (v->block_count && !v->block_starts[0]) { v->consumed_bytes+=v->blocks[0].size; ngs2_pop_block(v); ++dropped; }
    if (v->at9) { Atrac9ReleaseHandle(v->at9); v->at9=NULL; }
    v->at9_config=0;
    v->at9_byte=0; v->at9_sf_have=v->at9_sf_pos=0; v->at9_sf_ready=0; v->at9_frames=0; v->at9_count=v->at9_pos=0;
    v->at9_decoded=v->at9_retries=v->at9_errors=0; v->at9_skip=0;
    v->stream_wait=1;
    ngs2_stream_resume(v);
    if (reported++<60)
        ngs2_log("ngs2.block_end rack=%#x/%u voice=%u played_ms=%.0f dropped_chunks=%u queued=%u next_samples=%u next_skip=%u final=%d",
                 v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v),dropped,v->block_count,
                 v->block_count ? v->blocks[0].samples : 0,v->block_count ? v->blocks[0].skip : 0,v->stream_final);
}
/* The next decoded sample frame into frame[]; 0 when the waveform ends or the stream is dry. */
static int ngs2_at9_next(Ngs2Voice *v, float *frame) {
    if (v->streaming && v->stream_track) {
        if (v->stream_wait && !ngs2_stream_resume(v)) return 0;
        if (!v->stream_wait && v->stream_left==0) { ngs2_stream_advance(v); if (v->stream_wait) return 0; }
        if (!v->at9 && !ngs2_at9_open(v)) return 0;
    }
    if (!v->streaming && v->block<v->block_count) {
        const Ngs2Block *limit=&v->blocks[v->block];
        if (limit->samples && v->at9_emitted>=limit->samples) v->at9_pos=v->at9_count; /* drop the rest of the last superframe */
    }
    if (v->at9_pos>=v->at9_count && !ngs2_at9_decode(v)) return 0;
    for (uint32_t c=0;c<v->wave_channels;++c)
        frame[c]=(float)v->at9_pcm[(size_t)v->at9_pos*v->wave_channels+c]/32768.0f;
    ++v->at9_pos; ++v->at9_emitted;
    if (v->streaming && v->stream_track && v->stream_left) --v->stream_left;
    v->consumed+=1.0;
    return 1;
}
static void ngs2_run_at9(Ngs2Voice *v, uint32_t frames, double step) {
    if (!ngs2_at9_open(v)) return;
    while (v->at9_primed<2) { /* the resampler needs the frame before and the frame after */
        if (!ngs2_at9_next(v,v->at9_primed ? v->at9_cur : v->at9_prev)) {
            if (v->at9_starved || v->streaming) return; /* waiting for the game to refill its ring: silence meanwhile */
            ngs2_log("ngs2.at9_no_audio rack=%#x/%u voice=%u played_ms=%.0f",v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v));
            v->playing=0; return;
        }
        if (++v->at9_primed==2) v->at9_phase=0;
    }
    for (uint32_t f=0; f<frames; ++f) {
        while (v->at9_phase>=1.0) {
            memcpy(v->at9_prev,v->at9_cur,sizeof v->at9_prev);
            v->at9_phase-=1.0;
            if (!ngs2_at9_next(v,v->at9_cur)) {
                if (v->at9_starved || v->streaming) { v->at9_primed=1; return; }
                v->playing=0; return;
            }
        }
        float t=(float)v->at9_phase;
        for (uint32_t c=0;c<v->wave_channels;++c) v->out[c][f]=v->at9_prev[c]*(1.0f-t)+v->at9_cur[c]*t;
        v->at9_phase+=step;
    }
}
/* Voice events as reverse engineered in shadPS4 PR #3891: 0 resets the voice and starts it
 * (state 0x20000101), 1 pauses, 2 stops, 3 kills, 4 and 5 resume. */
#define NGS2_EVENT_RESET 0
#define NGS2_EVENT_PAUSE 1
#define NGS2_EVENT_STOP 2
#define NGS2_EVENT_KILL 3
#define NGS2_EVENT_RESUME_A 4
#define NGS2_EVENT_RESUME_B 5
static int ngs2_event1_pauses(void) { static int on=-1; if (on<0) on=getenv("B4S_NGS2_EVENT1_PAUSES")!=NULL; return on; }
/* B4S_NGS2_AUTOPLAY_BLOCKS=1 brings back the old behaviour (replacing the blocks starts the voice), for A/B listening. */
static int ngs2_autoplay_blocks(void) { static int on=-1; if (on<0) on=getenv("B4S_NGS2_AUTOPLAY_BLOCKS")!=NULL; return on; }
/* B4S_NGS2_PLAY_RESTARTS=1 brings back the old behaviour (every Play restarts), for A/B listening. */
static int ngs2_play_restarts(void) { static int on=-1; if (on<0) on=getenv("B4S_NGS2_PLAY_RESTARTS")!=NULL; return on; }
/* B4S, 2026-12-09: B4S_NGS2_SETUP_RESET=off brings back the old behaviour (a sampler setup keeps the voice's played
 * counters), for A/B listening (docs/research/bgm-restart-2026-12-09.md). */
static int ngs2_setup_resets(void) {
    static int on=-1;
    if (on<0) { const char *e=getenv("B4S_NGS2_SETUP_RESET"); on=!(e && !strcmp(e,"off")); }
    return on;
}
static void ngs2_event(Ngs2Voice *v, uint32_t event) {
    if (v->rack->id==NGS2_RACK_SAMPLER && (v->streaming || v->block_count>1 || ngs2_total_bytes(v)>=24576u)) { /* every event on a long voice, as the game sent it */
        static int seen;
        if (seen++<1500) ngs2_log("ngs2.event id=%u rack=%#x/%u voice=%u before: playing=%d paused=%d fresh=%d played_ms=%.0f queued=%u streaming=%d",
                                  event,v->rack->id,v->rack->serial,v->index,v->playing,v->paused,v->fresh,ngs2_played_ms(v),v->block_count,v->streaming);
    }
    if (event==NGS2_EVENT_RESET && v->rack->id==NGS2_RACK_SAMPLER && v->playing && !v->paused && !v->fresh && v->block_count>0 &&
        !ngs2_play_restarts()) {
        /* The game sends Play again while the voice is already playing its stream (seen right after a Resume, and
           600 ms into a dialogue line). Restarting the decoder at byte 0 of a ring that has been refilled since
           produced garbage or a repeated word. A Play after new blocks (fresh) is honoured. */
        static int reported;
        if (reported++<400) ngs2_log("ngs2.play_ignored rack=%#x/%u voice=%u played_ms=%.0f queued=%u streaming=%d",
                                     v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v),v->block_count,v->streaming);
        return;
    }
    switch (event) {
    case NGS2_EVENT_RESET: v->fresh=0; v->playing=1; ngs2_mark_active(v); v->paused=0; v->log_pending=1; v->block=0; v->repeats_done=0; v->position=0; v->consumed=0; v->consumed_bytes=0; ngs2_at9_restart(v); break;
    case NGS2_EVENT_STOP: case NGS2_EVENT_KILL: v->playing=0; v->paused=0; break;
    case NGS2_EVENT_PAUSE:
        /* Event 1 on a sampler voice: the game sends it twice to a voice it is finished with or interrupts (a dialogue line when an
           event cutscene starts). Treated as a pause the voice stayed playing=1, GetStateFlags kept answering 1, and the game waited
           for it forever (black screen, 590 flag polls a second). It now stops the voice; a later Resume still continues from the
           same position. B4S_NGS2_EVENT1_PAUSES=1 brings the old pause back. */
        if (v->rack->id==NGS2_RACK_SAMPLER && !ngs2_event1_pauses()) { v->playing=0; v->paused=0; }
        else v->paused=1;
        break;
    case NGS2_EVENT_RESUME_A: case NGS2_EVENT_RESUME_B: v->paused=0; v->playing=1; ngs2_mark_active(v); break;
    default: break;
    }
    if (event!=NGS2_EVENT_RESET && v->log_major) {
        static const char *const names[]={"reset","event1","stop","kill","resume","resume"};
        ngs2_log("ngs2.%s rack=%#x/%u voice=%u played_ms=%.0f",event<6 ? names[event] : "event",v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v));
    }
}
static void ngs2_param(Ngs2Voice *v, uint32_t id, const unsigned char *p, uint16_t size) {
    const unsigned char *b=p+8; /* after OrbisNgs2VoiceParamHeader */
    uint32_t u0=0, u1=0; float f1=0;
    if (size>=12) memcpy(&u0,b,4);
    if (size>=16) { memcpy(&u1,b+4,4); memcpy(&f1,b+4,4); }
    switch (id) {
    case 0x01: { /* matrix levels: matrixId, numLevels, aLevel[] */
        /* OrbisNgs2VoiceMatrixLevelsParam: matrixId, numLevels, pLevels */
        if (size >= 16) {
            uint32_t matrix_id = u0;
            uint32_t num_levels = u1;
            const float *levels = NULL;
            if (size >= 24) {
                uintptr_t ptr = 0;
                memcpy(&ptr, b + 8, 8);
                levels = (const float *)ptr;
            }
            if (matrix_id < NGS2_MAX_MATRICES && levels && num_levels <= NGS2_MAX_MATRIX_LEVELS &&
                ngs2_readable(levels, (size_t)num_levels * sizeof(float))) {
                v->matrix_levels_count[matrix_id] = num_levels;
                for (uint32_t k = 0; k < num_levels; ++k) {
                    float lvl = levels[k];
                    if (lvl < -4.0f) lvl = -4.0f;
                    else if (lvl > 4.0f) lvl = 4.0f;
                    v->matrix_levels[matrix_id][k] = lvl;
                }
            }
        }
        break;
    }
    case 0x02: /* port volume: port, level */
        if (size >= 16 && u0 < NGS2_MAX_PORTS) {
            float lvl = f1;
            if (lvl < -4.0f) lvl = -4.0f;
            else if (lvl > 4.0f) lvl = 4.0f;
            v->port_volume[u0] = lvl;
        }
        break;
    case 0x03: /* port matrix: port, matrixId */
        if (size >= 16 && u0 < NGS2_MAX_PORTS) {
            v->port_matrix[u0] = (u1 == 0xffffffffu || u1 >= NGS2_MAX_MATRICES) ? -1 : (int32_t)u1;
        }
        break;
    case 0x05: /* patch: port, destInputId, destHandle */
        if (size >= 24 && u0 < NGS2_MAX_PORTS) {
            uintptr_t dest = 0;
            memcpy(&dest, b + 8, 8);
            v->port_dest_input[u0] = u1;
            v->patch[u0] = as_voice(dest);
        }
        break;
    case 0x06: /* event */
        if (size>=12) ngs2_event(v,u0);
        break;
    case 0x10000000: /* sampler setup: format {type, channels, rate, config, ...}, flags */
        if (size>=20) {
            v->wave_type=u0; v->wave_channels=u1; memcpy(&v->wave_rate,b+8,4);
            if (size>=24) memcpy(&v->wave_config,b+12,4);
            if (!v->wave_channels || v->wave_channels>NGS2_MAX_CHANNELS) v->wave_channels=1;
            v->channels=v->wave_channels;
            v->block_count=0;
            ngs2_at9_restart(v);
            /* B4S, 2026-12-09 (docs/research/bgm-restart-2026-12-09.md): a setup starts the voice's counters again, so a
               voice used before reports what a new one does: GetState numDecodedSamples and decodedDataSize 0 until its
               new waveform plays. The game's BGM streamer (v1.02 0xe02980, audio thread, every grain) frees ring space by
               how much decodedDataSize grew since its last read; its release (0xe01dc0) zeroes that last read, and its
               start (0xe02040, stream thread) sends this setup, marks the stream active, and only then reads the first
               61,440 bytes. An update in between read the previous track's count from a reused voice (~319,000 bytes):
               the streamer took it as played, its fill level wrapped below zero, it never loaded or submitted another
               chunk, and the music went silent after 61,440 bytes (3.4 s), for good. A new voice reads 0 there. */
            if (ngs2_logging() && v->rack->id==NGS2_RACK_SAMPLER && v->streaming) {
                static int reported;
                if (reported++<200) ngs2_log("ngs2.setup rack=%#x/%u voice=%u type=%#x channels=%u old_played_ms=%.0f old_bytes=%llu reset=%d",
                                             v->rack->id,v->rack->serial,v->index,v->wave_type,v->wave_channels,ngs2_played_ms(v),
                                             (unsigned long long)v->consumed_bytes,ngs2_setup_resets());
                v->log_setup_state=1;
            }
            if (ngs2_setup_resets()) { v->consumed=0; v->consumed_bytes=0; }
        }
        break;
    case 0x10000001: /* waveform blocks: data, flags, numBlocks, aBlock */
        if (size>=32) {
            const unsigned char *data; const Ngs2Block *blocks; uint32_t count, flags;
            memcpy(&data,b,8); memcpy(&flags,b+8,4); memcpy(&count,b+12,4); memcpy(&blocks,b+16,8);
            /* B4S: the block array and each block's bytes must be readable guest memory. */
            if (blocks && (count > 4096 || !ngs2_readable(blocks, (size_t)count * sizeof(Ngs2Block)))) {
                static int reported;
                if (reported++<20) ngs2_log("ngs2.blocks_unreadable rack=%#x/%u voice=%u blocks=%p count=%u",v->rack->id,v->rack->serial,v->index,(const void *)blocks,count);
                break;
            }
            /* A streaming voice continues what is playing if it is actively playing and not paused.
               flags: bit 0 = streaming buffer active, bit 1 = stream segment end / continuation block.
               If switching streams, paused or stopped, blocks replace the waveform and unpause. */
            int append=((flags&3)!=0) && v->streaming && v->playing && !v->paused && blocks;
            uint32_t room=NGS2_MAX_BLOCKS-(append ? v->block_count : 0);
            uint32_t take=blocks ? (count<room ? count : room) : 0;
            if (take<count) ngs2_log("ngs2.blocks_truncated rack=%#x/%u voice=%u count=%u kept=%u append=%d",v->rack->id,v->rack->serial,v->index,count,take,append);
            if (!append) {
                v->wave_data=data;
                v->block_count=0;
                v->stream_final=0;
                v->streaming=(flags&3)!=0;
                v->block=0;
                v->repeats_done=0;
                v->position=0;
                v->consumed=0;
                v->consumed_bytes=0;
                /* New blocks do not start the voice. The game submits them, keeps refilling for about two seconds, and
                   starts the stream itself with events 5 and 0 in one call (seen in the event log). Starting here played
                   that preload, the refills overwrote the start of the ring, and the real Play then restarted on garbage. */
                if (ngs2_autoplay_blocks()) { v->paused=0; v->playing=1; ngs2_mark_active(v); }
                v->stream_total=(v->streaming && v->wave_type==0x40 && take && blocks[0].samples) ? blocks[0].samples : 0;
                v->log_pending=1;
                v->fresh=1;
                ngs2_at9_restart(v);
            }
            const int was_empty=v->block_count==0;
            const int was_final=v->stream_final;
            v->log_setup_state=0; /* B4S, 2026-12-09: B4S_NGS2_LOG, GetState after the setup no longer interesting */
            for (uint32_t k=0;k<take;++k) {
                if (blocks[k].size && !ngs2_readable(data+blocks[k].offset,blocks[k].size)) { /* B4S */
                    static int reported;
                    if (reported++<20) ngs2_log("ngs2.block_unreadable rack=%#x/%u voice=%u data=%p offset=%u size=%u",
                                                v->rack->id,v->rack->serial,v->index,(const void *)data,blocks[k].offset,blocks[k].size);
                    continue;
                }
                v->blocks[v->block_count]=blocks[k]; v->block_data[v->block_count]=data;
                v->block_starts[v->block_count]=(flags&2)==0; ++v->block_count;
            }
            if (take && append) v->at9_retries=0;
            if (take && v->streaming) v->stream_final=(flags&1)==0;
            if (!append) ngs2_stream_begin(v);
            else if (was_empty && v->block_count && v->wave_type==0x40 && v->block_starts[0] && (!v->stream_wait || was_final)) {
                /* The voice is playing and streaming from its previous track (Play came first, or was ignored) and a chunk that
                   begins a waveform block arrives with nothing queued: that is a new stream, not the next block of the old one
                   (that case is stream_wait without a final chunk). The decoder still holds a piece of the old stream's superframe and
                   its position; every later superframe then decoded shifted ('ATRAC9' of mixed bytes), the music stayed
                   silent and the chunks were thrown away one by one. Start clean at this chunk. */
                ngs2_at9_restart(v);
                static int reported;
                if (reported++<40) ngs2_log("ngs2.stream_begin_late rack=%#x/%u voice=%u samples=%u skip=%u was_final=%d wait=%d",v->rack->id,v->rack->serial,v->index,
                                            v->blocks[0].samples,v->blocks[0].skip,was_final,v->stream_wait);
            }
            if (ngs2_logging() && (v->streaming || ngs2_is_major(v))) { /* how a streaming game feeds its ring */
                static int reported;
                if (reported++<500) {
                    char list[360]=""; int n=0;
                    for (uint32_t k=0;k<count && k<4 && blocks && n>=0 && (size_t)n<sizeof list;++k)
                        n+=snprintf(list+n,sizeof list-(size_t)n," b%u{off=%u size=%u rep=%u skip=%u samples=%u user=%#llx}",k,blocks[k].offset,
                                    blocks[k].size,blocks[k].repeats,blocks[k].skip,blocks[k].samples,(unsigned long long)blocks[k].user);
                    ngs2_log("ngs2.blocks rack=%#x/%u voice=%u append=%d playing=%d played_ms=%.0f queued=%u data=%p flags=%#x count=%u%s",v->rack->id,v->rack->serial,v->index,
                             append,v->playing,ngs2_played_ms(v),v->block_count,(const void *)data,flags,count,list);
                }
            }
        }
        break;
    case 0x10000005: { /* pitch: ratio */
        float ratio; memcpy(&ratio,b,4);
        if (ratio>0.0f && ratio<16.0f) v->pitch=ratio;
        break;
    }
    case 0x20000000: case 0x20010000: case 0x30000000: /* submixer / mastering setup: numIoChannels, flags */
        if (u0 && u0<=NGS2_MAX_CHANNELS) v->channels=u0;
        break;
    case 0x20010001: { /* submixer matrix coefficients / volume levels */
        /* Sony Ngs2 Submixer Matrix (0x1b0b0 / 0x4df0): pairs of (in_ch, out_ch, gain) */
        if (size >= 24) {
            uint32_t n1 = u0, n2 = u1;
            uint32_t total = n1 + n2;
            uintptr_t ptr = 0;
            memcpy(&ptr, b + 8, 8);
            const unsigned char *desc = (const unsigned char *)ptr;
            if (desc && total <= 64 && ngs2_readable(desc, (size_t)total * 12)) {
                for (uint32_t k = 0; k < total; ++k) {
                    uint32_t in_ch = 0, out_ch = 0; float gain = 1.0f;
                    memcpy(&in_ch, desc + k * 12, 4);
                    memcpy(&out_ch, desc + k * 12 + 4, 4);
                    memcpy(&gain, desc + k * 12 + 8, 4);
                    if (gain < -4.0f) gain = -4.0f;
                    else if (gain > 4.0f) gain = 4.0f;
                    if (in_ch < NGS2_MAX_CHANNELS && out_ch < NGS2_MAX_CHANNELS) {
                        uint32_t idx = out_ch * NGS2_MAX_CHANNELS + in_ch;
                        if (idx < NGS2_MAX_MATRIX_LEVELS) {
                            v->matrix_levels[0][idx] = gain;
                            v->matrix_levels_count[0] = NGS2_MAX_MATRIX_LEVELS;
                        }
                    }
                }
            }
        }
        break;
    }
    case 0x10000008: /* sampler user FX: handler, userData0..2 */
    case 0x20000004: /* submixer user FX: handler, userData0..2 */
        if (size>=40) { memcpy(&v->fx,b,8); memcpy(v->fx_data,b+8,24); }
        break;
    case 0x30000005: /* mastering output: render buffer index */
        v->output_buffer=u0;
        break;
    default: { /* matrices, envelope, filters, effects: accepted, not applied; each id is logged once */
        static uint32_t seen[64]; static int seen_count; int known=0;
        for (int k=0;k<seen_count;++k) if (seen[k]==id) known=1;
        if (!known && seen_count<64) {
            seen[seen_count++]=id;
            ngs2_log("ngs2.param_not_applied id=%#x rack=%#x/%u voice=%u size=%u first=%#x second=%#x",id,v->rack->id,v->rack->serial,v->index,size,u0,u1);
        }
        break;
    }
    }
}
static ABI int32_t ngs2_voice_control(uintptr_t handle, const unsigned char *params) {
    Ngs2Voice *v=as_voice(handle);
    if (!v) return NGS2_INVALID_VOICE_HANDLE;
    Ngs2System *s=v->rack->system;
    pthread_mutex_lock(&s->lock);
    for (int count=0; params && count<256; ++count) { /* B4S: a bounded walk of a checked list */
        if (!ngs2_readable(params,8)) break;
        uint16_t size; int16_t next; uint32_t id;
        memcpy(&size,params,2); memcpy(&next,params+2,2); memcpy(&id,params+4,4);
        if (size>=8 && ngs2_readable(params,size)) ngs2_param(v,id,params,size);
        if (next<=0) break;
        params+=next;
    }
    pthread_mutex_unlock(&s->lock);
    return ORBIS_OK;
}
/* GetStateFlags reports the low byte of the state: 0x01 while the voice plays (paused too). */
static uint32_t ngs2_state_flags(const Ngs2Voice *v) {
    if (!v->playing) return 0u;
    uint32_t flags = 0x20000101u;
    if (v->paused) flags |= 0x00000200u;
    return flags;
}
static ABI int32_t ngs2_voice_state(uintptr_t handle, unsigned char *state, uint64_t size) {
    Ngs2Voice *v=as_voice(handle);
    if (!v) return NGS2_INVALID_VOICE_HANDLE;
    ++v->state_calls;
    if (v->log_setup_state==1) { /* B4S, 2026-12-09: the read the BGM streamer makes between its setup and its first chunk */
        v->log_setup_state=2;
        ngs2_log("ngs2.state_after_setup rack=%#x/%u voice=%u call=%u playing=%d consumed=%.0f bytes=%llu queued=%u",v->rack->id,
                 v->rack->serial,v->index,v->state_calls,v->playing,v->consumed,(unsigned long long)v->consumed_bytes,v->block_count);
    }
    if (v->streaming && (v->state_calls<=3 || v->state_calls%60==0)) {
        static int reported;
        if (reported++<600) ngs2_log("ngs2.state voice=%u call=%u playing=%d consumed=%.0f bytes=%llu block=%u/%u",v->index,v->state_calls,v->playing,
                                     v->consumed,(unsigned long long)v->consumed_bytes,v->block,v->block_count);
    }
    if (!state || size<4 || !ngs2_readable(state,size<=256 ? (size_t)size : 4)) return NGS2_INVALID_OUT_ADDRESS;
    if (size<=256) memset(state,0,size);
    uint32_t flags=ngs2_state_flags(v);
    memcpy(state,&flags,4);
    /* OrbisNgs2SamplerVoiceState (48 bytes): flags, envelopeHeight, peakHeight, reserved,
     * numDecodedSamples @16, decodedDataSize @24, userData @32, waveformData @40. A game streaming
     * into a ring reads these to know how far playback has gone. */
    if (v->rack->id==NGS2_RACK_SAMPLER && size>=48) {
        float envelope=1.0f; memcpy(state+4,&envelope,4);
        uint64_t samples=(uint64_t)v->consumed; memcpy(state+16,&samples,8);
        memcpy(state+24,&v->consumed_bytes,8);
        if (v->block_count) {
            const Ngs2Block *blk=&v->blocks[v->block<v->block_count ? v->block : 0];
            memcpy(state+32,&blk->user,8);
            uint32_t bytes=v->wave_type==0x12 ? 2u : v->wave_type==0x13 ? 4u : 0u;
            const unsigned char *base=v->block_data[v->block<v->block_count ? v->block : 0];
            const unsigned char *at=base ? base+blk->offset : NULL;
            if (at && bytes) at+=(size_t)v->position*v->wave_channels*bytes;
            else if (at) at+=v->at9_byte;
            memcpy(state+40,&at,8);
        }
    }
    return ORBIS_OK;
}
static ABI int32_t ngs2_voice_flags(uintptr_t handle, uint32_t *flags) {
    Ngs2Voice *v=as_voice(handle);
    if (!v) return NGS2_INVALID_VOICE_HANDLE;
    if (!flags || !ngs2_readable(flags,sizeof *flags)) return NGS2_INVALID_OUT_ADDRESS;
    *flags=ngs2_state_flags(v) & 0xffu;
    ++v->flag_calls;
    return ORBIS_OK;
}
static uint32_t ngs2_block_frames(const Ngs2Voice *v, const Ngs2Block *blk) {
    uint32_t bytes=v->wave_type==0x12 ? 2 : v->wave_type==0x13 ? 4 : 0;
    if (!bytes) return 0;
    uint32_t frames=blk->size/(bytes*v->wave_channels);
    return blk->samples && blk->samples<frames ? blk->samples : frames;
}
/* B4S, 2026-12-06: returns the frames written to out[0..wave_channels) for PCM (0x12, 0x13): frames [0, n) of
 * every channel; the lean render clears only the rest (ngs2_run_voice). Other formats: 0, the caller cleared. */
static uint32_t ngs2_run_sampler(Ngs2Voice *v, uint32_t frames, uint32_t system_rate) {
    if (!v->block_count) return 0;
    double step=(double)v->pitch*(v->wave_rate ? (double)v->wave_rate/system_rate : 1.0);
    if (v->wave_type==0x40) { ngs2_run_at9(v,frames,step); return 0; }
    if (v->wave_type!=0x12 && v->wave_type!=0x13) {
        static uint32_t seen[8]; static int seen_count; int known=0;
        for (int k=0;k<seen_count;++k) if (seen[k]==v->wave_type) known=1;
        if (!known && seen_count<8) {
            char what[400]; seen[seen_count++]=v->wave_type; ngs2_describe(v,what,sizeof what);
            ngs2_log("ngs2.unsupported_waveform rack=%#x/%u voice=%u %s",v->rack->id,v->rack->serial,v->index,what);
        }
        return 0;
    }
    /* B4S: the block and its length change only in the loop below (VoiceControl waits on the system
     * lock), so they are worked out once, not per frame; the position and the sample format are kept
     * in locals (the stores to out[] made the compiler reload them for every sample). Same arithmetic. */
    const Ngs2Block *blk=&v->blocks[v->block<NGS2_MAX_BLOCKS ? v->block : NGS2_MAX_BLOCKS-1];
    uint32_t length=v->playing ? ngs2_block_frames(v,blk) : 0;
    const uint32_t channels=v->wave_channels;
    const int pcm16=v->wave_type==0x12;
    double position=v->position, consumed=v->consumed;
    /* B4S_AUDIO_LEAN: PCM16 at step 1.0 from a whole position stays on whole positions, where the interpolation
     * weight t is 0: a/32768*(1-0) + b/32768*0 is a/32768 exactly (adding b*0 changes nothing, a zero's sign
     * included, with or without a fused multiply-add), so the samples up to the block's end convert in a run.
     * Whole positions and counts below 2^53 add up exactly, so position and consumed move by the run at once
     * (consumed one frame at a time when it carries a fraction from an earlier pitch). */
    const int run=ngs2_lean==1 && pcm16 && step==1.0 && position>=0.0 && position<9007199254740992.0 &&
                  position==(double)(uint64_t)position;
    const int whole_consumed=consumed>=0.0 && consumed<9007199254740992.0 && consumed==(double)(uint64_t)consumed;
    uint32_t f=0;
    while (f<frames && v->playing) {
        while (length && position>=length) {
            position-=length;
            if (!v->streaming && (blk->repeats==0xffffffffu || v->repeats_done<blk->repeats)) { ++v->repeats_done; continue; }
            v->repeats_done=0;
            if (v->streaming) {                        /* the next queued block, or silence until the game sends one */
                ngs2_pop_block(v);
                if (!v->block_count) { length=0; position=0; break; }
            } else if (++v->block>=v->block_count) { v->playing=0; break; }
            blk=&v->blocks[v->block];
            length=ngs2_block_frames(v,blk);
        }
        if (!v->playing) break;
        if (!length) { if (!v->streaming) v->playing=0; break; }
        const unsigned char *base=v->block_data[v->block];
        if (!base) break;
        base+=blk->offset;
        if (run) {
            const uint32_t at=(uint32_t)position;
            uint32_t n=length-at;
            if (n>frames-f) n=frames-f;
            const unsigned char *src=base+(size_t)at*channels*2;
            for (uint32_t c=0;c<channels;++c) {
                float *dst=v->out[c]+f;
                for (uint32_t k=0;k<n;++k) {
                    int16_t a; memcpy(&a,src+((size_t)k*channels+c)*2,2);
                    dst[k]=(float)a/32768.0f;
                }
            }
            f+=n;
            position+=(double)n;
            if (whole_consumed) consumed+=(double)n;
            else for (uint32_t k=0;k<n;++k) consumed+=step;
            continue;
        }
        uint32_t i0=(uint32_t)position, i1=i0+1<length ? i0+1 : i0;
        float t=(float)(position-i0);
        if (pcm16) {
            const unsigned char *s0=base+(size_t)i0*channels*2, *s1=base+(size_t)i1*channels*2;
            for (uint32_t c=0;c<channels;++c) {
                int16_t a, b; memcpy(&a,s0+c*2,2); memcpy(&b,s1+c*2,2);
                v->out[c][f]=(float)a/32768.0f*(1.0f-t)+(float)b/32768.0f*t;
            }
        } else {
            const unsigned char *s0=base+(size_t)i0*channels*4, *s1=base+(size_t)i1*channels*4;
            for (uint32_t c=0;c<channels;++c) {
                float a, b; memcpy(&a,s0+c*4,4); memcpy(&b,s1+c*4,4);
                v->out[c][f]=a*(1.0f-t)+b*t;
            }
        }
        position+=step;
        consumed+=step;
        ++f;
    }
    v->position=position; v->consumed=consumed;
    v->consumed_bytes=(uint64_t)v->consumed*v->wave_channels*(v->wave_type==0x12 ? 2u : 4u);
    return f;
}
/* OrbisNgs2UserFxProcessContext. The game's callback runs as guest code (B4S: through FEX). */
typedef struct { float **channels; uintptr_t data[3]; uint32_t flags, channel_count, grain, rate; } Ngs2UserFxContext;
/* B4S: the channels a voice's buffers carry (a sampler writes its waveform's channels). */
static uint32_t ngs2_voice_channels(const Ngs2Voice *v) {
    uint32_t n=v->channels>v->wave_channels ? v->channels : v->wave_channels;
    return n ? (n<NGS2_MAX_CHANNELS ? n : NGS2_MAX_CHANNELS) : 1;
}
static void ngs2_run_voice(Ngs2Voice *v, uint32_t frames, uint32_t rate) {
    const uint32_t used=ngs2_voice_channels(v);
    const int sampler=v->rack->id==NGS2_RACK_SAMPLER;
    if (ngs2_lean==1 && sampler && (v->wave_type==0x12 || v->wave_type==0x13)) {
        /* B4S_AUDIO_LEAN: the PCM sampler writes frames [0, n) of its wave_channels (fixed during the call); the
         * frames and channels it left are cleared after it, as the clear before it would have left them. */
        const uint32_t written_channels=v->wave_channels<used ? v->wave_channels : used;
        const uint32_t written=ngs2_run_sampler(v,frames,rate);
        for (uint32_t c=0;c<used;++c) {
            const uint32_t from=c<written_channels ? written : 0; /* written <= frames */
            if (from<frames) memset(v->out[c]+from,0,(frames-from)*sizeof(float));
        }
    } else if (ngs2_lean==1 && !sampler) {
        /* B4S_AUDIO_LEAN: out = in for the voice's channels without a copy: the buffers swap (the render cleared
         * this voice's input before the sends; the old output becomes the next render's input and is cleared
         * then). Channels past v->channels are never read except by an effect, which gets them cleared below;
         * those up to `used` are cleared as before. */
        float (*swap)[NGS2_MAX_GRAIN]=v->out;
        v->out=v->in;
        v->in=swap;
        for (uint32_t c=v->channels;c<used;++c) memset(v->out[c],0,frames*sizeof(float));
    } else {
        for (uint32_t c=0;c<used;++c) memset(v->out[c],0,frames*sizeof(float));
        if (sampler) ngs2_run_sampler(v,frames,rate);
        else for (uint32_t c=0;c<v->channels;++c) memcpy(v->out[c],v->in[c],frames*sizeof(float));
    }
    if (v->fx) {
        /* B4S: the effect may touch every channel it is given: those the voice does not use are
         * cleared for it. */
        for (uint32_t c=used;c<NGS2_MAX_CHANNELS;++c) memset(v->out[c],0,frames*sizeof(float));
        float *channels[NGS2_MAX_CHANNELS];
        for (uint32_t c=0;c<NGS2_MAX_CHANNELS;++c) channels[c]=v->out[c];
        Ngs2UserFxContext context={channels,{v->fx_data[0],v->fx_data[1],v->fx_data[2]},0,v->channels,frames,rate};
        const uint64_t t0=ngs2_stats_state==1 ? ngs2_now_ns() : 0;
        B4S_GUEST_CALL1(v->fx,&context);
        if (t0) { ngs2_stats_add(&ngs2_stats_fx_ns,ngs2_now_ns()-t0); ngs2_stats_add(&ngs2_stats_fx_calls,1); }
    }
    if (ngs2_measure)
        for (uint32_t c=0;c<v->channels;++c) for (uint32_t f=0;f<frames;++f) if (fabsf(v->out[c][f])>v->peak_seen) v->peak_seen=fabsf(v->out[c][f]);
}
static void ngs2_send(Ngs2Voice *v, uint32_t frames) {
    for (int p=0;p<NGS2_MAX_PORTS;++p) {
        Ngs2Voice *d=v->patch[p];
        if (!d || !d->playing) continue;

        /* Port 1 on sampler voices (rack 0x1000) targets the wet/reverb send rack (0x2001).
           In clean-room HLE without dedicated DSP reverb, passing dry signal at full gain (1.0)
           into 0x2001 sums duplicate phase-aligned dialogue back into master, causing harsh echo/flanging.
           Mute or heavily attenuate wet send to keep dialogue clean and single-voiced. */
        if (v->rack && v->rack->id==NGS2_RACK_SAMPLER && d->rack && d->rack->id==0x2001) continue;

        float level=v->port_volume[p];
        if (fabsf(level) < 1e-6f) continue;

        int mat=v->port_matrix[p];
        uint32_t mat_count=(mat>=0 && mat<NGS2_MAX_MATRICES) ? v->matrix_levels_count[mat] : 0;

        if (mat>=0 && mat<NGS2_MAX_MATRICES && mat_count>0) {
            const float *mlevels=v->matrix_levels[mat];
            uint32_t src_channels=v->channels ? v->channels : 1;
            uint32_t dst_channels=d->channels ? d->channels : 1;
            if (src_channels>NGS2_MAX_CHANNELS) src_channels=NGS2_MAX_CHANNELS;
            if (dst_channels>NGS2_MAX_CHANNELS) dst_channels=NGS2_MAX_CHANNELS;

            for (uint32_t dc=0; dc<dst_channels; ++dc) {
                for (uint32_t sc=0; sc<src_channels; ++sc) {
                    uint32_t idx=dc*src_channels + sc;
                    if (idx>=mat_count) break;
                    float gain=mlevels[idx]*level;
                    if (fabsf(gain)<1e-6f) continue;
                    for (uint32_t f=0; f<frames; ++f)
                        d->in[dc][f]+=v->out[sc][f]*gain;
                }
            }
        } else {
            uint32_t channels=v->channels<d->channels ? v->channels : d->channels;
            if (v->channels==1 && d->channels>=2) {
                /* A mono source feeding stereo/surround destination:
                   Apply spatial pan bias if this is a twin stereo voice pair */
                float gl = 1.0f, gr = 1.0f;
                if (v->spatial_pan_mode == 1) { gl = 1.0f; gr = 0.05f; } /* Left bias */
                else if (v->spatial_pan_mode == 2) { gl = 0.05f; gr = 1.0f; } /* Right bias */

                for (uint32_t f=0;f<frames;++f) {
                    float s = v->out[0][f] * level;
                    d->in[0][f] += s * gl;
                    d->in[1][f] += s * gr;
                }
            } else {
                for (uint32_t c=0;c<channels;++c)
                    for (uint32_t f=0;f<frames;++f) d->in[c][f]+=v->out[c][f]*level;
            }
        }
    }
}
/* B4S: the render buffers the game passed, checked when their address or size changes. */
static int ngs2_buffers_ok(const Ngs2RenderBuffer *buffers, uint32_t count) {
    static const void *seen_ptr[8]; static uint64_t seen_size[8];
    if (!buffers || !count) return 1;
    if (count>8 || !ngs2_readable(buffers,(size_t)count*sizeof *buffers)) return 0;
    for (uint32_t b=0;b<count;++b) {
        if (!buffers[b].buffer || !buffers[b].size) continue;
        if (seen_ptr[b]==buffers[b].buffer && seen_size[b]==buffers[b].size) continue;
        if (!ngs2_readable(buffers[b].buffer,(size_t)buffers[b].size)) return 0;
        seen_ptr[b]=buffers[b].buffer; seen_size[b]=buffers[b].size;
    }
    return 1;
}
static ABI int32_t ngs2_render(void *system, const Ngs2RenderBuffer *buffers, uint32_t count) {
    Ngs2System *s=as_system(system);
    if (!s) return NGS2_INVALID_SYSTEM_HANDLE;
    if (!ngs2_buffers_ok(buffers,count)) {
        static int reported;
        if (reported++<10) fprintf(stderr,"Ngs2: SystemRender with unreadable buffers (%p, %u): skipped\n",(const void *)buffers,count);
        return NGS2_INVALID_OUT_ADDRESS;
    }
    ngs2_buffer_count=count;
    uint32_t frames=s->grain;
    if (buffers && count && buffers[0].channels)
        frames=(uint32_t)(buffers[0].size/((uint64_t)buffers[0].channels*sizeof(float)));
    if (!frames || frames>NGS2_MAX_GRAIN) frames=s->grain;
    const uint64_t render_t0=ngs2_stats_on() ? ngs2_now_ns() : 0;
    pthread_mutex_lock(&s->lock);
    /* B4S: the playing voices, in rack and voice order, gathered once; the passes below walked every
     * voice of every rack (hundreds, most of them idle) up to a dozen times a render. A voice started
     * by an effect callback during this render runs from the next one. */
    uint32_t live=0, total=0;
    for (Ngs2Rack *r=s->racks; r; r=r->next) total+=r->voice_count;
    if (total>s->live_cap) {
        Ngs2Voice **grown=realloc(s->live,(size_t)total*sizeof *grown);
        if (grown) { s->live=grown; s->live_cap=total; }
    }
    for (Ngs2Rack *r=s->racks; r; r=r->next) {
        if (ngs2_lean==1 && r->active) {
            /* B4S_AUDIO_LEAN: the voices whose bit is set, in voice order (every playing voice has one); stopped
             * ones lose it. Voices that are not playing keep their last level: it is read only as a patch target's
             * (never run, never a source) and set again when the voice plays. Samplers' inputs are never read:
             * not cleared. */
            const uint32_t words=(r->voice_count+63)/64;
            for (uint32_t w=0;w<words;++w)
                for (uint64_t bits=r->active[w]; bits; bits&=bits-1) {
                    const uint32_t i=w*64+(uint32_t)__builtin_ctzll(bits);
                    Ngs2Voice *v=&r->voices[i];
                    if (!v->playing) { r->active[w]&=~(1ull<<(i&63)); continue; }
                    v->level=0; v->done=0;
                    if (live<s->live_cap) {
                        s->live[live++]=v;
                        if (r->id!=NGS2_RACK_SAMPLER) {
                            const uint32_t used=ngs2_voice_channels(v);
                            for (uint32_t c=0;c<used;++c) memset(v->in[c],0,frames*sizeof(float));
                        }
                    }
                }
            continue;
        }
        for (uint32_t i=0;i<r->voice_count;++i) {
            Ngs2Voice *v=&r->voices[i];
            v->level=0; v->done=0;
            if (v->playing && live<s->live_cap) {
                s->live[live++]=v;
                const uint32_t used=ngs2_voice_channels(v); /* B4S: only the channels it mixes */
                for (uint32_t c=0;c<used;++c) memset(v->in[c],0,frames*sizeof(float));
            }
        }
    }
    /* Depth of each playing voice in the patch graph: sources before the voices they feed. */
    int max_level=0;
    for (int pass=0, changed=1; changed && pass<16; ++pass) {
        changed=0;
        for (uint32_t k=0;k<live;++k) {
            Ngs2Voice *v=s->live[k];
            if (!v->playing) continue;
            for (int p=0;p<NGS2_MAX_PORTS;++p)
                if (v->patch[p] && v->patch[p]->level<=v->level) {
                    v->patch[p]->level=v->level+1; changed=1;
                    if (v->level+1>max_level) max_level=v->level+1;
                }
        }
    }
    for (int level=0; level<=max_level; ++level)
        for (uint32_t k=0;k<live;++k) {
            Ngs2Voice *v=s->live[k];
            if (!v->playing || v->paused || v->level!=level) continue;
            if (v->log_pending) ngs2_log_start(v);
            int was_playing=v->playing;
            ngs2_run_voice(v,frames,s->rate);
            if (v->rack->id==NGS2_RACK_SAMPLER && v->log_major) { /* a streaming voice running dry, and recovering */
                int starved_now=v->streaming && (v->block_count==0 || v->at9_starved);
                if (starved_now!=v->log_starved) {
                    v->log_starved=starved_now;
                    if (starved_now) ngs2_log("ngs2.starved rack=%#x/%u voice=%u played_ms=%.0f queued=%u",v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v),v->block_count);
                    else ngs2_log("ngs2.refilled rack=%#x/%u voice=%u played_ms=%.0f queued=%u",v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v),v->block_count);
                }
            }
            ngs2_send(v,frames);
            if (was_playing && !v->playing && v->log_major) ngs2_log_end(v);
            if (v->playing && v->streaming && v->wave_type==0x40 && v->stream_final && v->block_count==0 &&
                (v->stream_wait || (v->at9_starved && v->at9_pos>=v->at9_count && !v->at9_sf_ready))) {
                /* The last chunk the game submitted (flags bit 0 clear) has been played out and nothing follows: the voice is
                   finished. A voice that stays 'playing' here is waited on forever (black screen, a thread spinning on the
                   state flags). A looping waveform never gets here: the game keeps submitting its loop block. */
                v->playing=0; v->paused=0;
                ngs2_log("ngs2.end rack=%#x/%u voice=%u reason=stream_complete played_ms=%.0f total_samples=%u",
                         v->rack->id,v->rack->serial,v->index,ngs2_played_ms(v),v->stream_total);
                v->log_major=0; v->stream_total=0;
            }
        }
    /* Mastering voices write their render buffer: 32-bit float, interleaved. */
    for (uint32_t b=0; buffers && b<count; ++b)
        if (buffers[b].buffer && buffers[b].size) memset(buffers[b].buffer,0,buffers[b].size);
    for (Ngs2Rack *r=s->racks; r; r=r->next) {
        if (r->id!=NGS2_RACK_MASTERING) continue;
        for (uint32_t i=0;i<r->voice_count;++i) {
            Ngs2Voice *v=&r->voices[i];
            if (!v->playing || v->output_buffer>=count) continue;
            const Ngs2RenderBuffer *out=&buffers[v->output_buffer];
            if (!out->buffer || !out->channels) continue;
            uint32_t channels=out->channels<v->channels ? out->channels : v->channels;
            uint64_t room=out->size/((uint64_t)out->channels*sizeof(float));
            float *dst=out->buffer;
            for (uint32_t f=0; f<frames && f<room; ++f)
                for (uint32_t c=0;c<channels;++c) dst[(size_t)f*out->channels+c] += v->out[c][f];
        }
    }
    pthread_mutex_unlock(&s->lock);
    if (render_t0) {
        ngs2_stats_add(&ngs2_stats_render_ns,ngs2_now_ns()-render_t0);
        ngs2_stats_add(&ngs2_stats_renders,1); ngs2_stats_add(&ngs2_stats_live,live); ngs2_stats_add(&ngs2_stats_voices,total);
        ngs2_stats_report();
    }
    if (ngs2_measure) ngs2_log_summary(s);
    ngs2_log_maybe_flush();
    return ORBIS_OK;
}
/* OrbisNgs2WaveformInfo (shadPS4 ngs2.h): format{type,channels,rate,config,frameOffset,frameMargin},
 * dataOffset, dataSize, loopBegin, loopEnd, numSamples, ..., numBlocks, aBlock[4]. */
typedef struct {
    uint32_t type, channels, rate, config, frame_offset, frame_margin;
    uint32_t data_offset, data_size, loop_begin, loop_end, samples;
    uint32_t unit_size, unit_samples, units_per_frame, frame_size, frame_samples, delay_samples;
    uint32_t blocks;
    struct { uint32_t offset, size, repeats, skip, samples, reserved; uint64_t user; } block[4];
} Ngs2WaveformInfo;
static uint32_t le32(const unsigned char *p) { return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }
/* RIFF/WAVE (PCM or ATRAC9 in a RIFF container): format, data range and sample count. */
static int32_t ngs2_parse(const unsigned char *data, uint64_t size, Ngs2WaveformInfo *info) {
    if (!info) return NGS2_INVALID_OUT_ADDRESS;
    memset(info,0,sizeof *info);
    if (!data || size<12 || memcmp(data,"RIFF",4) || memcmp(data+8,"WAVE",4)) return NGS2_INVALID_WAVEFORM_DATA;
    uint32_t format=0, bits=16, fact_samples=0, fact_delay=0, block_align=0, config=0, loop_start=0, loop_stop=0;
    int has_loop=0;
    for (uint64_t pos=12; pos+8<=size;) {
        uint32_t chunk=le32(data+pos+4);
        const unsigned char *body=data+pos+8;
        int is_data=!memcmp(data+pos,"data",4);
        if (pos+8+chunk>size && !is_data) break;
        if (!memcmp(data+pos,"fmt ",4) && chunk>=16) {
            format=data[pos+8]|data[pos+9]<<8;
            info->channels=body[2]|body[3]<<8;
            info->rate=le32(body+4);
            block_align=body[12]|body[13]<<8;
            bits=body[14]|body[15]<<8;
            if (chunk>=52) config=le32(body+44); /* ATRAC9 WAVEFORMATEXTENSIBLE: configData */
        } else if (!memcmp(data+pos,"fact",4) && chunk>=4) {
            fact_samples=le32(body);
            if (chunk>=8) fact_delay=le32(body+4);
        } else if (!memcmp(data+pos,"smpl",4) && chunk>=36+24 && le32(body+28)>0) { /* first loop: id, type, start, end */
            loop_start=le32(body+36+8); loop_stop=le32(body+36+12); has_loop=1;
        } else if (is_data) {
            info->data_offset=(uint32_t)(pos+8);
            info->data_size=chunk;
            if (pos+8+chunk>size) break; /* the sound runs past what was read: nothing after it is needed */
        }
        pos+=8+chunk+(chunk&1);
    }
    if (!info->data_size || !info->channels) return NGS2_INVALID_WAVEFORM_DATA;
    info->type=format==1 ? (bits==8 ? 0x10 : 0x12) : 0x40; /* PCM U8/I16LE, else ATRAC9 */
    info->config=config;
    info->samples=fact_samples ? fact_samples : (format==1 && bits ? info->data_size/(info->channels*(bits/8)) : 0);
    info->unit_size=block_align;
    info->delay_samples=fact_delay;
    if (info->type==0x40 && config) {
        void *probe=Atrac9GetHandle();
        if (probe && !b4s_atrac9_init(probe,(unsigned char *)&config)) {
            Atrac9CodecInfo ci; Atrac9GetCodecInfo(probe,&ci);
            info->unit_samples=(uint32_t)ci.frameSamples;
            info->units_per_frame=(uint32_t)ci.framesInSuperframe;
            info->frame_size=(uint32_t)ci.superframeSize;
            info->frame_samples=(uint32_t)(ci.frameSamples*ci.framesInSuperframe);
        }
        if (probe) Atrac9ReleaseHandle(probe);
    }
    info->loop_begin=has_loop ? loop_start : 0;
    info->loop_end=has_loop ? loop_stop : (info->samples ? info->samples-1 : 0);
    /* The format is handed back to CalcWaveformBlock: where the sound data starts in the waveform, and the
       decoder delay in samples (ATRAC9 starts decoding that much before the first sample it plays). */
    info->frame_offset=info->data_offset;
    info->frame_margin=info->type==0x40 ? fact_delay : 0;
    info->blocks=1;
    info->block[0].offset=info->data_offset;
    info->block[0].size=info->data_size;
    info->block[0].samples=info->samples;
    info->block[0].skip=fact_delay;
    /* Loop point (RIFF "smpl", positions in the decoder's timeline, which starts fact_delay samples before the first sample
       played): block 0 plays up to the end of the loop, block 1 is the loop body with an infinite repeat count. The game keeps
       submitting block 1 for as long as the voice plays - the stage music loops that way; without it the music ended after
       one pass and stayed silent until something started another track. */
    if (has_loop && loop_stop>loop_start && !getenv("B4S_NGS2_NO_LOOP_BLOCKS")) {
        const uint64_t end=(uint64_t)loop_stop+1;
        if (info->type==0x40 && info->frame_samples && info->frame_size) {
            const uint64_t per=info->frame_samples, sf=info->frame_size;
            uint64_t last0=(end+per-1)/per, first=loop_start/per, last1=last0;
            uint64_t size0=last0*sf, off1=first*sf, size1=(last1-first)*sf;
            if (size0>info->data_size) size0=info->data_size;
            if (off1<info->data_size) {
                if (off1+size1>info->data_size) size1=info->data_size-off1;
                info->block[0].size=(uint32_t)size0;
                info->block[0].samples=end>fact_delay ? (uint32_t)(end-fact_delay) : (uint32_t)end;
                info->block[1].offset=(uint32_t)(info->data_offset+off1);
                info->block[1].size=(uint32_t)size1;
                info->block[1].repeats=0xffffffffu;
                info->block[1].skip=(uint32_t)(loop_start-first*per);
                info->block[1].samples=(uint32_t)(end-loop_start);
                info->blocks=2;
            }
        } else if (info->type==0x12 || info->type==0x10) {
            const uint64_t fb=(uint64_t)info->channels*(info->type==0x12 ? 2u : 1u);
            if (end*fb<=info->data_size && fb) {
                info->block[0].size=(uint32_t)(end*fb);
                info->block[0].samples=(uint32_t)end;
                info->block[1].offset=(uint32_t)(info->data_offset+(uint64_t)loop_start*fb);
                info->block[1].size=(uint32_t)((end-loop_start)*fb);
                info->block[1].repeats=0xffffffffu;
                info->block[1].skip=0;
                info->block[1].samples=(uint32_t)(end-loop_start);
                info->blocks=2;
            }
        }
    }
    return ORBIS_OK;
}
static ABI int32_t ngs2_parse_data(const unsigned char *data, uint64_t size, Ngs2WaveformInfo *info) {
    if (!info || !ngs2_readable(info,sizeof *info)) return NGS2_INVALID_OUT_ADDRESS;
    /* B4S: the parser reads chunk headers within the first `size` bytes; a waveform in memory is
     * checked at both ends of what it can read (up to 1 MiB in: it stops at the data chunk). */
    if (!data || !ngs2_readable(data,size<(1u<<20) ? (size_t)size : (1u<<20))) {
        memset(info,0,sizeof *info);
        return NGS2_INVALID_WAVEFORM_DATA;
    }
    int32_t rc=ngs2_parse(data,size<(1u<<20) ? size : (1u<<20),info);
    static int reported;
    if (rc && reported++<50) ngs2_log("ngs2.parse_data_failed rc=%#x size=%llu",(unsigned)rc,(unsigned long long)size);
    return rc;
}
static ABI int32_t ngs2_parse_file(const char *path, uint64_t offset, Ngs2WaveformInfo *info) {
    if (!info || !ngs2_readable(info,sizeof *info)) return NGS2_INVALID_OUT_ADDRESS;
    if (!path || !ngs2_readable(path,1)) return NGS2_INVALID_WAVEFORM_DATA;
    int fd=(int)runtime_file_open(path,0,0);
    if (fd<0) return NGS2_INVALID_WAVEFORM_DATA;
    unsigned char header[4096]; /* only the header: the data is read by the game itself */
    int64_t got=runtime_file_pread(fd,header,sizeof header,(int64_t)offset);
    runtime_file_close(fd);
    int32_t rc=got>0 ? ngs2_parse(header,(uint64_t)got,info) : NGS2_INVALID_WAVEFORM_DATA;
    static int reported;
    if (reported++<200) ngs2_log("ngs2.parse_file path=%s offset=%llu rc=%#x type=%#x channels=%u rate=%u samples=%u data_size=%u loop=%u..%u blocks=%u b0{off=%u size=%u skip=%u samples=%u} b1{off=%u size=%u rep=%u skip=%u samples=%u}",path,
                                 (unsigned long long)offset,(unsigned)rc,info->type,info->channels,info->rate,info->samples,info->data_size,
                                 info->loop_begin,info->loop_end,info->blocks,info->block[0].offset,info->block[0].size,info->block[0].skip,info->block[0].samples,
                                 info->block[1].offset,info->block[1].size,info->block[1].repeats,info->block[1].skip,info->block[1].samples);
    return rc;
}
/* The bytes of a waveform that hold `samples` samples from sample `position`, as a block a sampler voice can play.
 * format = {type, channels, rate, config, frameOffset, frameMargin}; frameOffset and frameMargin are what
 * ParseWaveform* returned (data start, decoder delay). The block offset is in the same coordinates as a parsed
 * waveform's blocks (the data start included). ATRAC9 starts a superframe early after a seek so that the
 * overlap of the first frame is right, and the block's skip drops that lead-in again. */
static ABI int32_t ngs2_calc_block(const void *format, uint32_t position, uint32_t samples, void *block, uint64_t arg5, uint64_t arg6) {
    if (!block || !ngs2_readable(block,sizeof(Ngs2Block))) return NGS2_INVALID_OUT_ADDRESS;
    Ngs2Block out; memset(&out,0,sizeof out);
    uint32_t f[6]={0};
    if (format && ngs2_readable(format,sizeof f)) memcpy(f,format,sizeof f);
    else format=NULL;
    int result=ORBIS_OK;
    if (!format) result=NGS2_INVALID_WAVEFORM_DATA;
    else if (f[0]==0x10 || f[0]==0x12 || f[0]==0x13) {
        uint32_t frame_bytes=f[1]*(f[0]==0x13 ? 4u : f[0]==0x12 ? 2u : 1u);
        out.offset=f[4]+position*frame_bytes;
        out.size=out.offset+samples*frame_bytes; /* Sony Ngs2: end offset so (end - start) == size */
        out.samples=samples;
    } else if (f[0]==0x40 && f[3]) {
        void *probe=Atrac9GetHandle(); Atrac9CodecInfo ci;
        unsigned char config[4]; memcpy(config,&f[3],4);
        if (!probe || b4s_atrac9_init(probe,config)) result=NGS2_INVALID_WAVEFORM_DATA;
        else {
            Atrac9GetCodecInfo(probe,&ci);
            uint64_t per_superframe=(uint64_t)ci.frameSamples*(uint64_t)ci.framesInSuperframe;
            if (!per_superframe || ci.superframeSize<=0) result=NGS2_INVALID_WAVEFORM_DATA;
            else {
                uint64_t begin=(uint64_t)position+f[5];                  /* in the decoder's own timeline */
                uint64_t first=begin/per_superframe;
                /* Capcom MT Framework passes `samples` as the loop end point in the file timeline (e.g. 4171836),
                 * not the remaining duration. When position > 0, calculating (begin + samples) double-counted the
                 * seek position, producing out.size far larger than data_size and causing the feeder to overread into
                 * adjacent subfiles (ASCII "ver."). */
                uint64_t end_sample=(uint64_t)samples+f[5];
                if (end_sample<begin) end_sample=begin;
                uint64_t last=(end_sample+per_superframe-1)/per_superframe;
                if (last<=first) last=first+1;
                /* Capcom MT Framework adds data chunk base offset to out.offset when seeking file.
                 * out.offset must be purely superframe-aligned stream byte offset, without f[4] added again. */
                out.offset=(uint32_t)(first*(uint64_t)ci.superframeSize);
                out.size=(uint32_t)(last*(uint64_t)ci.superframeSize); /* Sony Ngs2: end offset so (end - start) == size */
                out.skip=(uint32_t)(begin-first*per_superframe);
                out.samples=(uint32_t)(end_sample-begin);
            }
        }
        if (probe) Atrac9ReleaseHandle(probe);
    }
    memcpy(block,&out,sizeof out);
    static int reported;
    if (reported++<60)
        ngs2_log("ngs2.calc_block type=%#x channels=%u rate=%u config=%#x frame_offset=%u frame_margin=%u position=%u samples=%u -> offset=%u size=%u skip=%u samples=%u rc=%#x extra_args=%llu,%llu",
                 f[0],f[1],f[2],f[3],f[4],f[5],position,samples,out.offset,out.size,out.skip,out.samples,(unsigned)result,
                 (unsigned long long)arg5,(unsigned long long)arg6);
    return result;
}

/* B4S: B4S_NGS2=graph picks these over runtime_ngs2.inc's (runtime.c asks here first). */
static const RuntimeExport exports[]={
    {"sceNgs2SystemCreateWithAllocator",ngs2_system_create}, {"sceNgs2SystemDestroy",ngs2_system_destroy},
    {"sceNgs2RackCreateWithAllocator",ngs2_rack_create}, {"sceNgs2RackDestroy",ngs2_rack_destroy},
    {"sceNgs2RackGetVoiceHandle",ngs2_rack_voice}, {"sceNgs2VoiceControl",ngs2_voice_control},
    {"sceNgs2VoiceGetState",ngs2_voice_state}, {"sceNgs2VoiceGetStateFlags",ngs2_voice_flags},
    {"sceNgs2SystemRender",ngs2_render},
    {"sceNgs2ParseWaveformData",ngs2_parse_data}, {"sceNgs2ParseWaveformFile",ngs2_parse_file},
    {"sceNgs2CalcWaveformBlock",ngs2_calc_block},
};
uintptr_t runtime_ngs2_graph_resolve(const char *name) {
    static int mode=-1;
    if (mode<0) {
        const char *env=getenv("B4S_NGS2");
        mode=!(env && !strcmp(env,"legacy"));
        fprintf(stderr,"Ngs2: %s (B4S_NGS2=graph|legacy)\n",mode ? "Razz's sound graph" : "legacy mixer");
        if (mode) ngs2_lean_init(); /* B4S */
    }
    return mode ? runtime_lookup(exports,sizeof exports/sizeof *exports,name) : 0;
}
