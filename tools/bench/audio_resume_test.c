/* B4S-Android: sound late after an app switch, and late without one (docs/research/audio-resume-delay-2026-12-11.md),
 * replayed against runtime/pcport/runtime_audio.c on a Linux PC with a fake SDL audio device.
 * tools/bench/audio_resume_test.sh runs every scenario with the defaults and with the switches off.
 *
 * The fake device takes 960 frames from every unpaused stream each 20 ms (SDL's AAudio backend on the phones,
 * "device 960 frames a pull"). Two ports are open as in the game (main and BGM, 256-frame periods), each with a
 * producer thread calling sceAudioOutOutput as the game's sound threads do: paced by the clock, never by the device.
 * A marker (four frames at 0.5) is put into the main port's next period; the latency is the time from that
 * sceAudioOutOutput's return to the device playing the marker (the pull's time plus the marker's place in the pull).
 *
 *   pause:  1 s to settle, a marker (the baseline); the in-game menu's pause (b4s_audio_background(2)) for 1.5 s, a
 *           marker; the background pause (1) for 2 s, a marker; a 15 ms menu pause, a marker; 1 s more.
 *           Default: every marker within 30 ms of the baseline (the 15 ms pause: 45), no underrun, no latency guard
 *           drop. expect-late (B4S_AUDIO_RESUME_FLUSH=0 B4S_AUDIO_LATENCY_GUARD=0): the long pauses 350 ms late.
 *   stall:  the device starts 1 s after the ports (an AAudio start that takes long), a marker 3 s later; then the
 *           device stops pulling for 1 s without a pause (an AAudio stall), a marker 3.5 s later. No b4s_audio_background.
 *           Default: both markers under 160 ms. expect-late (B4S_AUDIO_LATENCY_GUARD=0): both over 350 ms.
 *   slips:  a marker (the baseline), then for 20 s the device misses one pull a second (an underflow: 20 ms of
 *           silence played, nothing taken), then a marker. Default: within 100 ms of the baseline. expect-late
 *           (B4S_AUDIO_LATENCY_GUARD=0): 300 ms or more over it (20 slips of 20 ms).
 *   drift, fastdrift: the device's clock 1 % slower / faster than CLOCK_MONOTONIC for 20 s. Default: the marker within
 *           60 ms of the baseline, no underrun, nothing dropped (the pace follows). expect-late
 *           (B4S_AUDIO_LATENCY_GUARD=0): 150 ms or more late (slow), at least one underrun (fast).
 *
 * B4S_AUDIO_LATENCY_GUARD=pace or =drop runs one half of the guard (the comparison in the doc's section 5.5).
 *
 *   audio_resume_test <pause|stall|slips|drift|fastdrift> [expect-late] */
#define _GNU_SOURCE
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <SDL3/SDL.h>

/* ---- the runtime's helpers that runtime_audio.c uses ---- */
#include "runtime.h"
void log_write(LogLevel level, const char *subsystem, const char *fmt, ...) {
    (void)level;
    va_list args;
    va_start(args, fmt);
    printf("[%s] ", subsystem);
    vprintf(fmt, args);
    printf("\n");
    va_end(args);
}
void compat_sleep_ns(uint64_t ns) {
    struct timespec t = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)};
    while (nanosleep(&t, &t)) {}
}
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}

/* ---- the fake SDL audio device ---- */
#define STREAM_FRAMES (1 << 17)
#define MAX_STREAMS 8
#define PULL_FRAMES 960
struct SDL_AudioStream {
    pthread_mutex_t lock;
    float data[STREAM_FRAMES * 2];
    size_t head, count;
    int paused, main;
};
static SDL_AudioStream *s_streams[MAX_STREAMS];
static pthread_mutex_t s_streams_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_device_stop;
static _Atomic uint64_t s_device_hold_until_ns; /* the device takes nothing before this time */
static _Atomic int s_device_slip_every;         /* every Nth pull is missed (0: none) */
static _Atomic int s_device_slow_ppm;           /* the device's clock: + slower than CLOCK_MONOTONIC, - faster */

bool SDL_InitSubSystem(SDL_InitFlags flags) { (void)flags; return true; }
const char *SDL_GetCurrentAudioDriver(void) { return "fake"; }
const char *SDL_GetError(void) { return ""; }
bool SDL_SetCurrentThreadPriority(SDL_ThreadPriority priority) { (void)priority; return true; }
SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec,
                                           SDL_AudioStreamCallback callback, void *userdata) {
    (void)devid, (void)spec, (void)callback, (void)userdata;
    SDL_AudioStream *s = calloc(1, sizeof *s);
    pthread_mutex_init(&s->lock, NULL);
    s->paused = 1;
    pthread_mutex_lock(&s_streams_lock);
    for (int i = 0; i < MAX_STREAMS; ++i)
        if (!s_streams[i]) { s_streams[i] = s; s->main = i == 0; break; }
    pthread_mutex_unlock(&s_streams_lock);
    return s;
}
void SDL_DestroyAudioStream(SDL_AudioStream *s) {
    pthread_mutex_lock(&s_streams_lock);
    for (int i = 0; i < MAX_STREAMS; ++i)
        if (s_streams[i] == s) s_streams[i] = NULL;
    pthread_mutex_unlock(&s_streams_lock);
    free(s);
}
bool SDL_PauseAudioStreamDevice(SDL_AudioStream *s) { pthread_mutex_lock(&s->lock); s->paused = 1; pthread_mutex_unlock(&s->lock); return true; }
bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *s) { pthread_mutex_lock(&s->lock); s->paused = 0; pthread_mutex_unlock(&s->lock); return true; }
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *s) { (void)s; return 2; }
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID devid, SDL_AudioSpec *spec, int *sample_frames) {
    (void)devid;
    spec->format = SDL_AUDIO_F32;
    spec->channels = 2;
    spec->freq = 48000;
    if (sample_frames) *sample_frames = PULL_FRAMES;
    return true;
}
int SDL_GetAudioStreamQueued(SDL_AudioStream *s) {
    pthread_mutex_lock(&s->lock);
    const int bytes = (int)(s->count * 2 * sizeof(float));
    pthread_mutex_unlock(&s->lock);
    return bytes;
}
bool SDL_PutAudioStreamData(SDL_AudioStream *s, const void *buf, int len) {
    const float *in = buf;
    const size_t frames = (size_t)len / (2 * sizeof(float));
    pthread_mutex_lock(&s->lock);
    for (size_t i = 0; i < frames && s->count < STREAM_FRAMES; ++i, ++s->count) {
        const size_t w = (s->head + s->count) % STREAM_FRAMES;
        s->data[w * 2] = in[i * 2];
        s->data[w * 2 + 1] = in[i * 2 + 1];
    }
    pthread_mutex_unlock(&s->lock);
    return true;
}
bool SDL_ClearAudioStream(SDL_AudioStream *s) {
    pthread_mutex_lock(&s->lock);
    s->head = s->count = 0;
    pthread_mutex_unlock(&s->lock);
    return true;
}

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
static _Atomic uint64_t s_marker_put_ns, s_marker_played_ns;
static _Atomic int s_marker_request;

static void *device_main(void *arg) {
    (void)arg;
    uint64_t next = mono_ns();
    unsigned pulls = 0;
    while (!__atomic_load_n(&s_device_stop, __ATOMIC_ACQUIRE)) {
        const int64_t pull_ns = (int64_t)PULL_FRAMES * 1000000000 / 48000;
        next += (uint64_t)(pull_ns + pull_ns * atomic_load(&s_device_slow_ppm) / 1000000);
        struct timespec t = {(time_t)(next / 1000000000u), (long)(next % 1000000000u)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL)) {}
        if (next < atomic_load(&s_device_hold_until_ns)) continue;
        const int slip = atomic_load(&s_device_slip_every);
        if (slip && ++pulls % (unsigned)slip == 0) continue;
        pthread_mutex_lock(&s_streams_lock);
        for (int i = 0; i < MAX_STREAMS; ++i) {
            SDL_AudioStream *s = s_streams[i];
            if (!s) continue;
            pthread_mutex_lock(&s->lock);
            if (!s->paused) {
                const size_t take = s->count < PULL_FRAMES ? s->count : PULL_FRAMES;
                for (size_t f = 0; f < take; ++f) {
                    const size_t r = (s->head + f) % STREAM_FRAMES;
                    if (s->main && fabsf(s->data[r * 2]) > 0.25f && atomic_load(&s_marker_put_ns) &&
                        !atomic_load(&s_marker_played_ns))
                        atomic_store(&s_marker_played_ns, next + (uint64_t)f * 1000000000u / 48000u);
                }
                s->head = (s->head + take) % STREAM_FRAMES;
                s->count -= take;
            }
            pthread_mutex_unlock(&s->lock);
        }
        pthread_mutex_unlock(&s_streams_lock);
    }
    return NULL;
}

#include "runtime_audio.c"

static int s_producers_stop;
typedef struct { int32_t handle; int main; } Producer;
static void *producer_main(void *arg) {
    const Producer *pr = arg;
    int16_t pcm[256 * 2];
    while (!__atomic_load_n(&s_producers_stop, __ATOMIC_ACQUIRE)) {
        memset(pcm, 0, sizeof pcm);
        const int mark = pr->main && atomic_load(&s_marker_request);
        if (mark)
            for (int f = 100; f < 104; ++f) pcm[f * 2] = pcm[f * 2 + 1] = 16384;
        audio_output(pr->handle, pcm);
        if (mark) {
            atomic_store(&s_marker_played_ns, 0);
            atomic_store(&s_marker_put_ns, mono_ns());
            atomic_store(&s_marker_request, 0);
        }
    }
    return NULL;
}

static void sleep_ms(unsigned ms) { compat_sleep_ns((uint64_t)ms * 1000000u); }
/* The latency of a marker put now, in ms (-1: not played within 2 s). */
static double marker_ms(void) {
    atomic_store(&s_marker_put_ns, 0);
    atomic_store(&s_marker_played_ns, 0);
    atomic_store(&s_marker_request, 1);
    const uint64_t give_up = mono_ns() + 2000000000u;
    while (mono_ns() < give_up) {
        const uint64_t put = atomic_load(&s_marker_put_ns), played = atomic_load(&s_marker_played_ns);
        if (put && played) return ((double)played - (double)put) / 1e6;
        sleep_ms(2);
    }
    return -1.0;
}
static unsigned guard_drops(void) { return ports[0].guard_drops_total + ports[8].guard_drops_total; }

static int scenario_pause(int expect_late) {
    sleep_ms(1000);
    const double base = marker_ms();
    const unsigned underruns_base = ports[0].underruns;
    printf("baseline: %.1f ms\n", base);
    sleep_ms(300);
    b4s_audio_background(2);
    sleep_ms(1500);
    b4s_audio_background(0);
    sleep_ms(300);
    const double menu = marker_ms();
    printf("after a 1.5 s in-game menu pause: %.1f ms\n", menu);
    sleep_ms(300);
    b4s_audio_background(1);
    sleep_ms(2000);
    b4s_audio_background(0);
    sleep_ms(300);
    const double back = marker_ms();
    printf("after 2 s in the background: %.1f ms\n", back);
    sleep_ms(300);
    b4s_audio_background(2);
    sleep_ms(15);
    b4s_audio_background(0);
    sleep_ms(300);
    const double brief = marker_ms();
    printf("after a 15 ms pause: %.1f ms\n", brief);
    sleep_ms(1000);
    const unsigned underruns = ports[0].underruns - underruns_base;
    printf("main port underruns since the baseline: %u, latency guard drops: %u\n", underruns, guard_drops());
    if (base < 0 || menu < 0 || back < 0 || brief < 0) { printf("FAIL: a marker was never played\n"); return 1; }
    if (expect_late) {
        if (menu - base >= 350 && back - base >= 350) { printf("OK: the old behaviour, late after a pause\n"); return 0; }
        printf("FAIL: expected the markers after the long pauses 350 ms or more late\n");
        return 1;
    }
    if (fabs(menu - base) <= 30 && fabs(back - base) <= 30 && brief - base <= 45 && underruns == 0 && !guard_drops()) {
        printf("OK: back to the baseline after every pause, no underrun, no guard drop\n");
        return 0;
    }
    printf("FAIL: late after a pause, an underrun or a guard drop in normal play\n");
    return 1;
}

static int scenario_stall(int expect_late) {
    /* the device's start was held for 1 s from before the ports opened (main) */
    sleep_ms(4000);
    const double start = marker_ms();
    printf("3 s after a device that started 1 s late: %.1f ms\n", start);
    atomic_store(&s_device_hold_until_ns, mono_ns() + 1000000000u);
    sleep_ms(4500);
    const double stall = marker_ms();
    printf("3.5 s after a 1 s device stall: %.1f ms\n", stall);
    printf("latency guard drops: %u\n", guard_drops());
    if (start < 0 || stall < 0) { printf("FAIL: a marker was never played\n"); return 1; }
    if (expect_late) {
        if (start >= 350 && stall >= 350) { printf("OK: the old behaviour, late after a device stall\n"); return 0; }
        printf("FAIL: expected both markers 350 ms or more late\n");
        return 1;
    }
    if (start < 160 && stall < 160) { printf("OK: back to normal after a late start and a stall\n"); return 0; }
    printf("FAIL: still late after a device stall\n");
    return 1;
}

static int scenario_slips(int expect_late) {
    sleep_ms(1000);
    const double base = marker_ms();
    printf("baseline: %.1f ms\n", base);
    atomic_store(&s_device_slip_every, 50); /* one missed pull a second */
    sleep_ms(20000);
    atomic_store(&s_device_slip_every, 0);
    sleep_ms(500);
    const double after = marker_ms();
    printf("after 20 s with one missed device pull a second: %.1f ms (latency guard drops %u)\n", after, guard_drops());
    if (base < 0 || after < 0) { printf("FAIL: a marker was never played\n"); return 1; }
    if (expect_late) {
        if (after - base >= 300) { printf("OK: the old behaviour, each missed pull stays as delay\n"); return 0; }
        printf("FAIL: expected 300 ms or more over the baseline\n");
        return 1;
    }
    if (after - base <= 100) { printf("OK: the delay stays bounded\n"); return 0; }
    printf("FAIL: the delay grew\n");
    return 1;
}

/* the device's clock 1 % slower (+10000) or faster (-10000) than the producer's for 20 s */
static int scenario_drift(int slow_ppm, int expect_late) {
    sleep_ms(1000);
    const double base = marker_ms();
    const unsigned underruns_base = ports[0].underruns;
    printf("baseline: %.1f ms\n", base);
    atomic_store(&s_device_slow_ppm, slow_ppm);
    sleep_ms(20000);
    const double after = marker_ms();
    atomic_store(&s_device_slow_ppm, 0);
    const unsigned underruns = ports[0].underruns - underruns_base;
    printf("after 20 s with a device clock %.0f %% %s: %.1f ms, main port underruns %u, latency guard drops %u\n",
           fabs(slow_ppm / 1e4), slow_ppm > 0 ? "slow" : "fast", after, underruns, guard_drops());
    if (base < 0 || after < 0) { printf("FAIL: a marker was never played\n"); return 1; }
    if (expect_late) {
        if (slow_ppm > 0 ? after - base >= 150 : underruns >= 1) {
            printf("OK: the old behaviour, %s\n", slow_ppm > 0 ? "the delay grows with the drift" : "the ring runs dry");
            return 0;
        }
        printf("FAIL: expected the drift to show\n");
        return 1;
    }
    if (fabs(after - base) <= 60 && underruns == 0 && !guard_drops()) {
        printf("OK: the pace follows the drift, no underrun, nothing dropped\n");
        return 0;
    }
    printf("FAIL: the drift was not followed\n");
    return 1;
}

int main(int argc, char **argv) {
    const char *scenario = argc > 1 ? argv[1] : "pause";
    const int expect_late = argc > 2 && !strcmp(argv[2], "expect-late");
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!strcmp(scenario, "stall")) atomic_store(&s_device_hold_until_ns, mono_ns() + 1000000000u);
    pthread_t device;
    pthread_create(&device, NULL, device_main, NULL);
    audio_init();
    /* sceAudioOutOpen(user, type, index, 256 frames, 48 kHz, S16 stereo) */
    Producer main_port = {audio_open(0, 0, 0, 256, 48000, 1), 1};
    Producer bgm_port = {audio_open(0, 1, 0, 256, 48000, 1), 0};
    pthread_t producers[2];
    pthread_create(&producers[0], NULL, producer_main, &main_port);
    pthread_create(&producers[1], NULL, producer_main, &bgm_port);

    const int result = !strcmp(scenario, "stall")       ? scenario_stall(expect_late)
                       : !strcmp(scenario, "slips")     ? scenario_slips(expect_late)
                       : !strcmp(scenario, "drift")     ? scenario_drift(10000, expect_late)
                       : !strcmp(scenario, "fastdrift") ? scenario_drift(-10000, expect_late)
                                                        : scenario_pause(expect_late);

    __atomic_store_n(&s_producers_stop, 1, __ATOMIC_RELEASE);
    pthread_join(producers[0], NULL);
    pthread_join(producers[1], NULL);
    runtime_audio_shutdown();
    __atomic_store_n(&s_device_stop, 1, __ATOMIC_RELEASE);
    pthread_join(device, NULL);
    return result;
}
