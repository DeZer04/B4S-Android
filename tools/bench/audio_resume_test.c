/* B4S-Android: the sound that stayed late after an app switch (docs/research/audio-resume-delay-2026-12-11.md), replayed
 * against runtime/pcport/runtime_audio.c on a Linux PC with a fake SDL audio device. tools/bench/audio_resume_test.sh
 * runs it with the default build and with B4S_AUDIO_RESUME_FLUSH=0.
 *
 * The fake device takes 960 frames from every unpaused stream each 20 ms (SDL's AAudio backend on the phones,
 * "device 960 frames a pull"). Two ports are open as in the game (main and BGM, 256-frame periods), each with a
 * producer thread calling sceAudioOutOutput as the game's sound threads do: paced by the clock, never by the device.
 * A marker (four frames at 0.5) is put into the main port's next period; the latency is the time from that
 * sceAudioOutOutput's return to the device playing the marker (the pull's time plus the marker's place in the pull).
 *
 * Sequence: 1 s to settle, a marker (the baseline); the in-game menu's pause (b4s_audio_background(2)) for 1.5 s, a
 * marker; the background pause (1) for 2 s, a marker; a 15 ms menu pause, a marker (nothing to drop); 1 s more.
 *
 *   audio_resume_test               exit 0: every marker after a pause within 30 ms of the baseline, no new underrun
 *   audio_resume_test expect-late   exit 0: the long pauses' markers 350 ms or more late (the old behaviour) */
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
    while (!__atomic_load_n(&s_device_stop, __ATOMIC_ACQUIRE)) {
        next += (uint64_t)PULL_FRAMES * 1000000000u / 48000u;
        struct timespec t = {(time_t)(next / 1000000000u), (long)(next % 1000000000u)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL)) {}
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

int main(int argc, char **argv) {
    const int expect_late = argc > 1 && !strcmp(argv[1], "expect-late");
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_t device;
    pthread_create(&device, NULL, device_main, NULL);
    audio_init();
    /* sceAudioOutOpen(user, type, index, 256 frames, 48 kHz, S16 stereo) */
    Producer main_port = {audio_open(0, 0, 0, 256, 48000, 1), 1};
    Producer bgm_port = {audio_open(0, 1, 0, 256, 48000, 1), 0};
    pthread_t producers[2];
    pthread_create(&producers[0], NULL, producer_main, &main_port);
    pthread_create(&producers[1], NULL, producer_main, &bgm_port);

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
    printf("main port underruns since the baseline: %u (ring %u frames, SDL queue %d frames)\n", underruns,
           ports[0].ring_avail, SDL_GetAudioStreamQueued(ports[0].stream) / 8);

    __atomic_store_n(&s_producers_stop, 1, __ATOMIC_RELEASE);
    pthread_join(producers[0], NULL);
    pthread_join(producers[1], NULL);
    runtime_audio_shutdown();
    __atomic_store_n(&s_device_stop, 1, __ATOMIC_RELEASE);
    pthread_join(device, NULL);

    if (base < 0 || menu < 0 || back < 0 || brief < 0) { printf("FAIL: a marker was never played\n"); return 1; }
    if (expect_late) {
        if (menu - base >= 350 && back - base >= 350) { printf("OK: the old behaviour, late after a pause\n"); return 0; }
        printf("FAIL: expected the markers after the long pauses 350 ms or more late\n");
        return 1;
    }
    /* The 15 ms pause keeps its 15 ms (below the drop threshold); the long ones come back to the baseline. */
    if (fabs(menu - base) <= 30 && fabs(back - base) <= 30 && brief - base <= 45 && underruns == 0) {
        printf("OK: back to the baseline after every pause, no underrun\n");
        return 0;
    }
    printf("FAIL: late after a pause or an underrun\n");
    return 1;
}
