/* libSceAudioOut on SDL3 audio streams. sceAudioOutOutput returns once per
 * buffer period on a steady clock, like PS4 hardware: FMOD's output thread
 * reads 256-frame slots out of its mixer's 512-frame ring, and returning in
 * bursts (whenever the device pulls a quantum) lets it overtake the mixer and
 * play stale halves - a click every 10.7 ms. The lowest SDL queue level of
 * each window is steered to two buffers (silence prefill on underrun, ±3%
 * cadence corrections), which also absorbs device clock drift. Without an audio device (headless runs, BB_AUDIO=none)
 * ports only follow the clock.
 * B4S, 2026-12-11: the ±3 % corrections were not in this code (the steering above was the SDL stream's target only);
 * latency_guard now does them on the SDL stream + ring level (its pace), plus a drop for jumps over 250 ms. */
#ifndef _GNU_SOURCE /* the pcport target defines it on the command line */
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <math.h>
#include <SDL3/SDL.h>
#ifdef _WIN32
#include <windows.h>
#include "log.h"
#endif

#define PORTS 25
/* The guest's audio thread writes here; a dedicated feeder thread drains the ring into the SDL
 * device. 96000 frames = 2.0 s at 48 kHz: an audio buffer cushion (shader compile, stage load)
 * drains the cushion instead of starving WASAPI/SDL. */
#define AUDIO_RING_FRAMES 96000
#define FEEDER_MAX_FRAMES 4096
#define AUDIO_MAX_QUEUE_FRAMES 24000 /* ~500 ms at 48 kHz max latency cap */
#define MOVIE_RING_FRAMES 96000      /* dedicated AvPlayer ring: 2 s of stereo float */
#define FADE_FRAMES 64
#define XFADE_FRAMES 256             /* B4S: the latency guard's splice, 5.3 ms */
#define GUARD_WINDOW_NS 1500000000ull /* B4S: the latency guard looks at the lowest queue level of 1.5 s */
#ifndef GUARD_REPORT_NS /* the host test (tools/bench/audio_resume_test.sh) shortens it */
#define GUARD_REPORT_NS 60000000000ull /* B4S: the "audio queue" line, once a minute per port */
#endif
#define GUARD_LOG_NS 10000000000ull  /* B4S: one latency guard line per port per 10 s at most */
#define ERR_NOT_OPENED ((int32_t)0x80260001)
#define ERR_INVALID_PORT ((int32_t)0x80260003)
#define ERR_INVALID_POINTER ((int32_t)0x80260004)
#define ERR_PORT_FULL ((int32_t)0x80260005)
#define ERR_INVALID_SIZE ((int32_t)0x80260006)
#define ERR_INVALID_FORMAT ((int32_t)0x80260007)
#define ERR_INVALID_FREQ ((int32_t)0x80260008)
#define ERR_INVALID_VOLUME ((int32_t)0x80260009)
#define ERR_INVALID_TYPE ((int32_t)0x8026000A)
#define ERR_ALREADY_INIT ((int32_t)0x8026000E)
#define ERR_NOT_INIT ((int32_t)0x8026000F)
#define VOLUME_0DB 32768

typedef struct {
    int used, type, channels, is_float, frames, sample_bytes, std_layout;
    int32_t volume[8];
    SDL_AudioStream *stream;
    uint64_t next_deadline_ns; /* next return of sceAudioOutOutput */
    uint64_t last_output_us;
    pthread_mutex_t lock;
    FILE *dump;                     /* BB_AUDIO_DUMP: raw converted PCM per port */
    int stats;
    uint64_t stat_start_ns, stat_last_ns, stat_max_gap_ns; /* BB_AUDIO_STATS */
    unsigned stat_starved, stat_buffers; int stat_min_queued;
    unsigned stat_low;              /* B4S: times the feeder found less than one device pull queued */
    uint32_t refill_owed;           /* B4S: periods returned at once after a stall (audio_refill_periods) */
    unsigned stat_refills; uint64_t stat_refill_frames;
    uint32_t call_count;
    /* Producer/consumer ring (stereo float) and the feeder thread that owns the SDL stream. */
    float ring[AUDIO_RING_FRAMES * 2];
    uint32_t ring_read, ring_write, ring_avail;
    uint32_t prefill_frames;        /* latency cushion: ~50 ms (BB_AUDIO_PREFILL_MS) */
    int primed;                     /* 1 once initial prefill reached; 0 on complete empty */
    pthread_t feeder;
    int feeder_running, feeder_stop;
#ifdef _WIN32
    HANDLE mmcss_handle;
    DWORD mmcss_task_idx;
#endif
    int silent, fade_pos;           /* underrun recovery: ramp to zero, then ramp new data in */
    float last_l, last_r, fade_l, fade_r;
    float limiter_gain;             /* sotc #426: dynamic envelope gain follower */
    unsigned underruns;
    int device_frames;              /* B4S: frames the device takes per pull (0: unknown); the feeder's target follows it */
    int device_frames_open;         /* B4S: the same when the feeder started (b4s_audio_background's resume line) */
    uint32_t pause_frames;          /* B4S: frames queued for the device (SDL stream + ring) when it was paused */
    /* B4S, 2026-12-11 (docs/research/audio-resume-delay-2026-12-11.md section 5): the latency guard (latency_guard). */
    int device_paused;              /* b4s_audio_background holds the device: the guard waits */
    uint64_t open_ns, guard_start_ns, guard_logged_ns, report_start_ns, last_wake_ns, wake_gap_max_ns;
    uint32_t guard_min, report_min, report_max;
    unsigned guard_unlogged, report_drops, guard_drops_total, since_low, since_empty, since_restarts, since_pauses;
    uint64_t guard_unlogged_frames, report_drop_frames;
    /* what the device took (put into SDL minus what is still queued) and the game gave, against the time the device ran
     * (paused time left out): since the last guard line (line_*) and since the last "audio queue" line (rep_*) */
    uint64_t put_frames, written_frames, active_ns;
    uint64_t line_consumed, line_written, line_active_ns, rep_consumed, rep_written, rep_active_ns;
    int pace_ppm;                   /* the latency guard's pace: + the game's periods come slower, - faster (ppm) */
    int pace_peak_slow, pace_peak_fast; uint64_t pace_slow_ns, pace_fast_ns; /* for the "audio queue" line */
    int xfade_len, xfade_pos;       /* the splice after a drop: the frames that would have played, faded out */
    float xfade[XFADE_FRAMES * 2];
} Port;
typedef struct { uint16_t output; uint8_t channel, reserved; int16_t volume; uint16_t reroute; uint64_t flag, reserved64[2]; } PortState;
_Static_assert(sizeof(PortState)==32,"AudioOut port state layout");

static pthread_mutex_t table_lock=PTHREAD_MUTEX_INITIALIZER;
static Port ports[PORTS];
static int initialized, sdl_ready=-1;
static size_t buffers_out, ports_opened;
/* Movie (AvPlayer) audio has its own producer/consumer ring. It must never share ports[0]:
 * sceAudioOutOutput also writes that ring every 5.33 ms (NGS2 silence or game audio), which
 * interleaved with the movie samples and made the opening song sound like a broken cassette.
 * Exactly one feeder (the first opened port, normally port 0) mixes this ring into its output. */
static float s_movie_ring[MOVIE_RING_FRAMES*2];
static uint32_t s_movie_read, s_movie_write, s_movie_avail;
static pthread_mutex_t s_movie_lock=PTHREAD_MUTEX_INITIALIZER;
static int s_movie_port=-1;
/* AvPlayer owns the movie soundtrack. While it is playing, the game's main/BGM ports may also
 * feed the same music; mixing both made the opening sound doubled. */
static int s_movie_active;
static uint64_t s_movie_last_write_ns;

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec; }
/* True while AvPlayer audio is queued or was written less than 1.5 s ago. The timeout keeps a
 * stopped/never-closed player from muting in-game BGM forever; an explicit close clears it. */
static int movie_audio_active(void) {
    pthread_mutex_lock(&s_movie_lock);
    const uint64_t now=now_ns();
    const int active=s_movie_active &&
                     (s_movie_avail>0 ||
                      (s_movie_last_write_ns && now-s_movie_last_write_ns<1500000000ull));
    pthread_mutex_unlock(&s_movie_lock);
    return active;
}
void runtime_audio_stop_movie(void) {
    LOG_INFO("audio", "Video/Audio movie stream stopped");
    pthread_mutex_lock(&s_movie_lock);
    s_movie_active=0;
    s_movie_last_write_ns=0;
    s_movie_read=s_movie_write=s_movie_avail=0;
    pthread_mutex_unlock(&s_movie_lock);
}
static void sleep_until(uint64_t deadline) {
#ifdef _WIN32
    /* winpthreads' clock_nanosleep only takes CLOCK_REALTIME (EINVAL otherwise). */
    for (uint64_t now=now_ns(); now<deadline; now=now_ns()) compat_sleep_ns(deadline-now);
#else
    struct timespec t={(time_t)(deadline/1000000000u),(long)(deadline%1000000000u)};
    while (clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL)) {}
#endif
}
static int sdl_audio(void) {
    if (sdl_ready<0) {
        const char *mode=getenv("BB_AUDIO");
        const char *mute=getenv("BB_MUTE");
        int disabled = (mute && (strcmp(mute,"1")==0 || strcmp(mute,"true")==0)) ||
                       (mode && (strcmp(mode,"none")==0 || strcmp(mode,"off")==0 ||
                                 strcmp(mode,"0")==0 || strcmp(mode,"mute")==0 ||
                                 strcmp(mode,"false")==0));
        sdl_ready = !disabled && SDL_InitSubSystem(SDL_INIT_AUDIO);
        printf("Runtime: audio backend %s\n", sdl_ready ? SDL_GetCurrentAudioDriver() : "timer (silent / muted)");
    }
    return sdl_ready;
}
/* B4S: the SDL queue level the feeder keeps: two device pulls and a period (see feeder_main). The port lock is held. */
static int feeder_target(const Port *p) {
    const int period=p->frames>0 ? p->frames : 256;
    int target=period*4;
    if (target<1024) target=1024;
    /* B4S: two pulls queued. 1024 frames against AAudio's 960 left one pull plus 64 frames:
     * when the feeder woke late the next pull came up short and SDL played silence for
     * the rest (crackle the feeder's underrun count never saw). */
    if (target<2*p->device_frames+period) target=2*p->device_frames+period;
    if (target>FEEDER_MAX_FRAMES) target=FEEDER_MAX_FRAMES;
    return target;
}
/* B4S: frames the port's device takes per pull (SDL's AAudio backend: 960, 20 ms); 0 when unknown. */
static int device_pull_frames(SDL_AudioStream *stream, SDL_AudioSpec *spec) {
    SDL_AudioSpec local;
    int frames=0;
    if (!spec) spec=&local;
    if (!stream || !SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream),spec,&frames) || frames<0) frames=0;
    return frames;
}
/* B4S: frames queued between the game and the device: the SDL stream and, with a feeder, its ring. The port lock is held. */
static uint32_t port_queued_frames(Port *p) {
    const int queued=p->stream ? SDL_GetAudioStreamQueued(p->stream)/(2*(int)sizeof(float)) : 0;
    return (uint32_t)(queued>0 ? queued : 0)+(p->feeder_running ? p->ring_avail : 0);
}
/* B4S, 2026-12-11 (docs/research/audio-resume-delay-2026-12-11.md): B4S_AUDIO_RESUME_FLUSH=0 keeps the backlog. */
static int resume_flush_on(void) {
    static int on=-1;
    if (on<0) { const char *e=getenv("B4S_AUDIO_RESUME_FLUSH"); on=!(e && e[0]=='0'); }
    return on;
}
/* B4S, 2026-12-11: at the return from a pause, drop what the game mixed while the device was paused, keeping the
 * newest audio at the level the port plays at (the feeder's SDL target plus the ring's prefill, ~95 ms at 48 kHz with
 * AAudio's 960-frame pulls). The SDL stream holds the audio from before the pause and is cleared; the ring keeps its
 * newest frames, which the feeder ramps in (FADE_FRAMES) on its next wake (4-8 ms; the device may play part of one pull
 * as silence meanwhile). A pause shorter than a device pull past that level is left alone. The port lock is held and
 * the device still paused, so the device takes nothing meanwhile; the feeder puts its data outside the lock, but while
 * the device is paused its SDL queue stays at the target and it has nothing to put. Returns the frames kept. */
static uint32_t port_drop_backlog(Port *p, uint32_t queued) {
    const uint32_t keep=(uint32_t)feeder_target(p)+p->prefill_frames;
    const uint32_t slack=(uint32_t)(p->device_frames>0 ? p->device_frames : 1024);
    if (queued<=keep+slack) return queued;
    const int sdl_frames=SDL_GetAudioStreamQueued(p->stream)/(2*(int)sizeof(float));
    SDL_ClearAudioStream(p->stream);
    /* the cleared frames were never taken by the device (the latency guard's accounting) */
    if (sdl_frames>0) p->put_frames=p->put_frames>(uint64_t)sdl_frames ? p->put_frames-(uint64_t)sdl_frames : 0;
    if (!p->feeder_running) return 0; /* the direct path pads its next period with silence */
    if (p->ring_avail>keep) {
        const uint32_t drop=p->ring_avail-keep;
        p->ring_read=(p->ring_read+drop)%AUDIO_RING_FRAMES;
        p->ring_avail=keep;
    }
    p->fade_pos=0;
    return p->ring_avail;
}
/* B4S, 2026-12-11 (docs/research/audio-resume-delay-2026-12-11.md section 5): the latency guard. The SDL stream and
 * the ring only ever gain what the device did not take: a pull that found the SDL stream short (the feeder late: SDL
 * plays silence for the rest), a device that started or stalled late (AAudio's start, an underflow of SDL's own buffer,
 * an error callback's rebuild), a device clock slower than the producer's. The producer is paced by CLOCK_MONOTONIC
 * and makes up anything under 8 periods, so nothing gave those frames back: the delay only grew, up to
 * AUDIO_MAX_QUEUE_FRAMES (500 ms; a tester's video: hits heard ~0.65 s late with no pause in the session). A device
 * faster than the producer did the opposite: the ring ran dry now and then (an underrun, a gap and a new prefill).
 * Each feeder takes the lowest SDL + ring level of every 1.5 s window (a device pull under the top, so the sawtooth of
 * the pulls does not count) and compares it with the port's normal lowest level (SDL target + prefill - one pull):
 *   - pace: the error steers the period sceAudioOutOutput waits (output_port), error / 2 s as a rate, at most +-3 %
 *     (PACE_MAX_PPM), nothing within +-10 ms. Above the level the game's sound threads hand over their periods a little
 *     slower and the device drains the extra: no sample is dropped and the pitch does not change (the device plays
 *     48 kHz as before); below it they come a little faster. Each window takes ~75 % of the error away, so small slips
 *     and clock drift never build up. Only the game's own sound clock runs up to 3 % slow or fast for a few seconds.
 *   - drop: a jump more than B4S_AUDIO_LATENCY_GUARD_MS (default 250) above the level (a device that started or
 *     stalled ~0.3 s late) would take the pace more than 8 s, so the oldest ring frames go at once, back to the level:
 *     never under it. The frames that would have played next fade out over XFADE_FRAMES while the kept ones fade in
 *     (a 5 ms splice). One line per drop names what came before it (at most one per port per 10 s).
 * Neither runs while the device is paused (the resume drops that backlog itself), the port primes or has no feeder.
 * Once a minute each port logs its queue's range, how far the device fell behind the clock and the pace it took
 * ("audio queue"). B4S_AUDIO_LATENCY_GUARD=0 turns both off (the lines stay), =pace or =drop keeps one. A port fed in
 * one sceAudioOutOutputs call with the first follows the first port's pace. The port lock is held; `note` gets the
 * lines to print after it is released. */
#define GUARD_PACE 1
#define GUARD_DROP 2
#define PACE_MAX_PPM 30000      /* +-3 % */
#define PACE_DEADBAND_FRAMES 480 /* 10 ms */
#define PACE_TIME_S 2           /* the error is taken away at error / PACE_TIME_S, up to PACE_MAX_PPM */
static int guard_mode(void) {
    static int mode=-1;
    if (mode<0) {
        const char *e=getenv("B4S_AUDIO_LATENCY_GUARD");
        mode=!e || !*e || !strcmp(e,"1") ? GUARD_PACE|GUARD_DROP : !strcmp(e,"pace") ? GUARD_PACE
            : !strcmp(e,"drop") ? GUARD_DROP : 0;
    }
    return mode;
}
static int guard_drop_frames(void) {
    static int frames=-1;
    if (frames<0) {
        const char *ms=getenv("B4S_AUDIO_LATENCY_GUARD_MS");
        long value=ms && *ms ? strtol(ms,NULL,10) : 250;
        if (value<30) value=30;
        if (value>450) value=450;
        frames=(int)value*48;
    }
    return frames;
}
static const char *port_group_name(const Port *p) {
    const int id=(int)(p-ports);
    return id<=7 ? "main" : id==8 ? "bgm" : id<=12 ? "voice" : "other";
}
/* since a mark: ms the device fell behind the time it ran (took less), and the game got ahead of it (the port lock is held) */
static double device_short_ms(const Port *p, uint64_t consumed, uint64_t mark_consumed, uint64_t mark_active_ns) {
    return ((double)p->active_ns-(double)mark_active_ns)/1e6-((double)consumed-(double)mark_consumed)/48.0;
}
static double game_over_ms(const Port *p, uint64_t mark_written, uint64_t mark_active_ns) {
    return ((double)p->written_frames-(double)mark_written)/48.0-((double)p->active_ns-(double)mark_active_ns)/1e6;
}
static const char *guard_mode_name(void) {
    switch (guard_mode()) {
    case GUARD_PACE|GUARD_DROP: return "";
    case GUARD_PACE: return ", no drops (B4S_AUDIO_LATENCY_GUARD=pace)";
    case GUARD_DROP: return ", no pace (B4S_AUDIO_LATENCY_GUARD=drop)";
    default: return ", guard off (B4S_AUDIO_LATENCY_GUARD=0)";
    }
}
static void latency_guard(Port *p, int queued, int device_frames, uint64_t now, uint64_t since_wake_ns, char *note,
                          size_t size) {
    const uint32_t total=(uint32_t)queued+p->ring_avail;
    const uint32_t keep=(uint32_t)feeder_target(p)+p->prefill_frames;
    const uint32_t pull=(uint32_t)(device_frames>0 ? device_frames : 1024);
    const uint64_t consumed=p->put_frames>(uint64_t)queued ? p->put_frames-(uint64_t)queued : 0;
    size_t len=0;
    note[0]='\0';
    if (!p->report_start_ns) {
        p->report_start_ns=now; p->report_min=UINT32_MAX; p->report_max=0;
        p->rep_consumed=p->line_consumed=consumed;
        p->rep_written=p->line_written=p->written_frames;
        p->rep_active_ns=p->line_active_ns=p->active_ns;
    }
    if (!p->device_paused && p->primed) { /* the level the port plays at, not a start or a re-prime */
        if (total<p->report_min) p->report_min=total;
        if (total>p->report_max) p->report_max=total;
    }
    if (p->pace_ppm>0) p->pace_slow_ns+=since_wake_ns;
    else if (p->pace_ppm<0) p->pace_fast_ns+=since_wake_ns;
    if (p->pace_ppm>p->pace_peak_slow) p->pace_peak_slow=p->pace_ppm;
    if (-p->pace_ppm>p->pace_peak_fast) p->pace_peak_fast=-p->pace_ppm;
    if (now-p->report_start_ns>=GUARD_REPORT_NS) {
        if (p->report_max) {
            const int n=snprintf(note,size,"Runtime: audio queue port %d (%s): %.0f-%.0f ms over the last %.0f s (normal level "
                                 "%.0f; SDL stream + ring, not the device's own buffer); in the %.0f s the device ran it fell "
                                 "%+.0f ms behind the clock, the game %+.0f ms ahead; the game's pace slower for %.1f s (up "
                                 "to %.1f %%), faster for %.1f s (up to %.1f %%); %u latency guard drops (%.0f ms)%s\n",
                                 (int)(p-ports),port_group_name(p),p->report_min/48.0,p->report_max/48.0,
                                 (now-p->report_start_ns)/1e9,keep/48.0,(p->active_ns-p->rep_active_ns)/1e9,
                                 device_short_ms(p,consumed,p->rep_consumed,p->rep_active_ns),
                                 game_over_ms(p,p->rep_written,p->rep_active_ns),p->pace_slow_ns/1e9,
                                 p->pace_peak_slow/1e4,p->pace_fast_ns/1e9,p->pace_peak_fast/1e4,
                                 p->report_drops,p->report_drop_frames/48.0,guard_mode_name());
            if (n>0) len=(size_t)n<size ? (size_t)n : size-1;
        }
        p->report_start_ns=now; p->report_min=UINT32_MAX; p->report_max=0; p->report_drops=0; p->report_drop_frames=0;
        p->rep_consumed=consumed; p->rep_written=p->written_frames; p->rep_active_ns=p->active_ns;
        p->pace_slow_ns=p->pace_fast_ns=0; p->pace_peak_slow=p->pace_peak_fast=0;
    }
    const int mode=guard_mode();
    if (!mode || p->device_paused || !p->primed || !p->feeder_running) { p->guard_start_ns=0; p->pace_ppm=0; return; }
    if (!p->guard_start_ns) { p->guard_start_ns=now; p->guard_min=total; return; }
    if (total<p->guard_min) p->guard_min=total;
    if (now-p->guard_start_ns<GUARD_WINDOW_NS) return;
    const uint32_t window_min=p->guard_min;
    p->guard_start_ns=now;
    p->guard_min=total;
    /* frames above (or under) the port's normal lowest level */
    const int32_t error=(int32_t)window_min-(int32_t)(keep-pull);
    if (mode & GUARD_PACE) {
        int64_t ppm=0;
        if (error>PACE_DEADBAND_FRAMES || error<-PACE_DEADBAND_FRAMES)
            ppm=(int64_t)error*1000000/(48000*PACE_TIME_S);
        if (ppm>PACE_MAX_PPM) ppm=PACE_MAX_PPM;
        if (ppm<-PACE_MAX_PPM) ppm=-PACE_MAX_PPM;
        p->pace_ppm=(int)ppm;
    }
    if (!(mode & GUARD_DROP) || error<=guard_drop_frames() || p->ring_avail<=XFADE_FRAMES) return;
    uint32_t drop=(uint32_t)error;
    if (drop>p->ring_avail-XFADE_FRAMES) drop=p->ring_avail-XFADE_FRAMES;
    for (int i=0; i<XFADE_FRAMES; ++i) {
        const uint32_t r=(p->ring_read+(uint32_t)i)%AUDIO_RING_FRAMES;
        p->xfade[i*2]=p->ring[r*2];
        p->xfade[i*2+1]=p->ring[r*2+1];
    }
    p->xfade_len=XFADE_FRAMES;
    p->xfade_pos=0;
    p->ring_read=(p->ring_read+drop)%AUDIO_RING_FRAMES;
    p->ring_avail-=drop;
    p->pace_ppm=0; /* back at the level */
    ++p->report_drops;
    ++p->guard_drops_total;
    p->report_drop_frames+=drop;
    if (p->guard_logged_ns && now-p->guard_logged_ns<GUARD_LOG_NS) {
        ++p->guard_unlogged;
        p->guard_unlogged_frames+=drop;
        return;
    }
    char more[96]="";
    if (p->guard_unlogged)
        snprintf(more,sizeof more,"; %u more drops (%.0f ms) since the last line",p->guard_unlogged,
                 p->guard_unlogged_frames/48.0);
    if (len+1<size)
        snprintf(note+len,size-len,"Runtime: audio latency guard: port %d (%s) held at least %.0f ms for %.1f s (normal level "
                 "%.0f), dropped %.0f ms (%d-frame crossfade); before it, in the %.0f s the device ran: it fell %+.0f ms "
                 "behind the clock, the game %+.0f ms ahead; %u feeder wakes with less than a device pull queued, %u with "
                 "none, longest feeder wake gap %.0f ms, %u game audio stalls (cadence restarts), %u device pauses, movie "
                 "%s, %.0f s after the port opened%s\n",
                 (int)(p-ports),port_group_name(p),window_min/48.0,GUARD_WINDOW_NS/1e9,keep/48.0,drop/48.0,XFADE_FRAMES,
                 (p->active_ns-p->line_active_ns)/1e9,device_short_ms(p,consumed,p->line_consumed,p->line_active_ns),
                 game_over_ms(p,p->line_written,p->line_active_ns),
                 p->since_low,p->since_empty,p->wake_gap_max_ns/1e6,p->since_restarts,p->since_pauses,
                 s_movie_active ? "playing" : "no",(now-p->open_ns)/1e9,more);
    p->guard_logged_ns=now;
    p->guard_unlogged=0;
    p->guard_unlogged_frames=0;
    p->since_low=p->since_empty=p->since_restarts=p->since_pauses=0;
    p->wake_gap_max_ns=0;
    p->line_consumed=consumed; p->line_written=p->written_frames; p->line_active_ns=p->active_ns;
}
/* B4S, 2026-12-07: the app in the background (gpu/shim/window.cpp WaitWhileBackground): the game stops at its
 * flip, but its sound threads go on mixing, so the device kept playing the last sounds over and over while the
 * player was in another app (a tester's "sound stuck"). Every open port's device is paused until the app is
 * back. B4S_BACKGROUND_PAUSE=0 keeps the old behaviour for the picture and the sound alike.
 * B4S, 2026-12-07: 2 is the in-game menu's pause (window.cpp WaitWhileMenuPaused), the same pause under its own name.
 * B4S, 2026-12-11 (docs/research/audio-resume-delay-2026-12-11.md): "the sound is late after switching apps, every
 * time". sceAudioOutOutput is paced by the clock, not by the device, so the game's sound threads went on handing over
 * a period every 5.3 ms while the device was paused (testers' BB_AUDIO_STATS: 938 buffers in 5 s during the pause);
 * the feeder kept the SDL queue at its target and the ring filled up to AUDIO_MAX_QUEUE_FRAMES (500 ms). Production
 * and playback then run at the same rate, so those ~450 ms stayed between the game and the speaker for the rest of
 * the session (the in-game menu's pause too). The resume now drops them (port_drop_backlog) and logs per port group
 * the frames queued at the pause, at the return and kept, and the device's pull size against the start's. */
void b4s_audio_background(int background) {
    static const char *const group_name[4]={"main","bgm","voice","other"};
    struct { int ports; uint32_t at_pause, at_return, kept; } groups[4];
    memset(groups,0,sizeof groups);
    const int flush=!background && resume_flush_on();
    int device_now=-1, device_open=-1;
    SDL_AudioSpec device_spec;
    memset(&device_spec,0,sizeof device_spec);
    pthread_mutex_lock(&table_lock);
    int n = 0;
    for (int i = 0; i < PORTS; ++i) {
        Port *p=&ports[i];
        if (!p->used || !p->stream) continue;
        if (background) {
            SDL_PauseAudioStreamDevice(p->stream);
            pthread_mutex_lock(&p->lock);
            p->pause_frames=port_queued_frames(p);
            p->device_paused=1;
            ++p->since_pauses;
            pthread_mutex_unlock(&p->lock);
        } else {
            pthread_mutex_lock(&p->lock);
            /* A device SDL rebuilt meanwhile (AAudio's error callback) may pull another size: the feeder follows. */
            const int pull=device_pull_frames(p->stream,&device_spec);
            if (device_now<0) { device_now=pull; device_open=p->device_frames_open; }
            if (pull>0 && p->feeder_running) p->device_frames=pull;
            const uint32_t queued=port_queued_frames(p);
            const uint32_t kept=flush ? port_drop_backlog(p,queued) : queued;
            const int g=i<=7 ? 0 : i==8 ? 1 : i<=12 ? 2 : 3;
            ++groups[g].ports;
            if (p->pause_frames>groups[g].at_pause) groups[g].at_pause=p->pause_frames;
            if (queued>groups[g].at_return) groups[g].at_return=queued;
            if (kept>groups[g].kept) groups[g].kept=kept;
            p->device_paused=0;
            p->guard_start_ns=0;           /* the latency guard starts a new window */
            p->xfade_pos=p->xfade_len;
            pthread_mutex_unlock(&p->lock);
            SDL_ResumeAudioStreamDevice(p->stream);
        }
        ++n;
    }
    pthread_mutex_unlock(&table_lock);
    printf("Runtime: audio %s (%d ports)\n",
           background == 2 ? "paused for the in-game menu" : background ? "paused in the background" : "resumed", n);
    if (!background && n) {
        char text[512];
        int len=snprintf(text,sizeof text,"Runtime: audio queued at the pause / at the return / kept (%s):",
                         flush ? "backlog dropped" : "B4S_AUDIO_RESUME_FLUSH=0, kept");
        for (int g=0; g<4; ++g) {
            if (!groups[g].ports || len<0 || len>=(int)sizeof text) continue;
            len+=snprintf(text+len,sizeof text-(size_t)len," %s x%d %u/%u/%u frames (%.0f/%.0f/%.0f ms);",
                          group_name[g],groups[g].ports,groups[g].at_pause,groups[g].at_return,groups[g].kept,
                          groups[g].at_pause/48.0,groups[g].at_return/48.0,groups[g].kept/48.0);
        }
        printf("%s device %d frames a pull (%d at the start), %d Hz %d ch\n",text,device_now,device_open,
               device_spec.freq,device_spec.channels);
    }
    fflush(stdout);
}

static int port_range(int type, int *first, int *last) {
    switch (type) {
    case 0: *first=0; *last=7; return 1;      /* main */
    case 1: *first=8; *last=8; return 1;      /* bgm */
    case 2: *first=9; *last=12; return 1;     /* voice */
    case 3: *first=13; *last=16; return 1;    /* personal */
    case 4: *first=17; *last=20; return 1;    /* pad speaker */
    case 126: *first=21; *last=22; return 1;  /* audio3d */
    case 127: *first=23; *last=24; return 1;  /* aux */
    default: return 0;
    }
}
static Port *port_of(int32_t handle, int32_t *error) {
    int id=handle & 0xff;
    if ((handle & 0x3f000000)!=0x20000000 || id>=PORTS) { *error=ERR_INVALID_PORT; return NULL; }
    if (!ports[id].used) { *error=ERR_NOT_OPENED; return NULL; }
    return &ports[id];
}
/* High quality soft knee limiter: transparent below threshold (0.7), smooth saturation above.
 * Prevents harsh digital clipping / square wave distortion when multiple loud SFX sum together. */
static inline float audio_soft_limit(float x) {
    if (x >= -0.7f && x <= 0.7f) return x;
    if (x > 0.7f) {
        float over = x - 0.7f;
        return 0.7f + 0.295f * tanhf(over / 0.295f);
    } else {
        float over = -x - 0.7f;
        return -(0.7f + 0.295f * tanhf(over / 0.295f));
    }
}
/* SotC #426: above threshold (and in multi-channel downmix/hits) a limiter with an
 * envelope keeps loud moments under control: gain drops in ~1 ms (attack) and recovers
 * over ~250 ms (release). Prevents audio clipping when multiple enemies are hit simultaneously. */
#define LIMITER_THRESHOLD 0.8f
static inline void limit_frame(Port *p, float *v, int n) {
    static const float attack = 0.0206f, release = 0.0000833f;
    float peak = 0.0f;
    for (int c = 0; c < n; ++c) {
        float a = fabsf(v[c]);
        if (a > peak) peak = a;
    }
    float target = peak > LIMITER_THRESHOLD ? LIMITER_THRESHOLD / peak : 1.0f;
    float g = p->limiter_gain;
    g += (target - g) * (target < g ? attack : release);
    p->limiter_gain = g;
    for (int c = 0; c < n; ++c) {
        v[c] = audio_soft_limit(v[c] * g);
    }
}
/* Dedicated feeder: keeps the SDL stream at four periods, takes PCM from the ring, and when the
 * ring runs dry keeps the device fed with silence so WASAPI never tears the stream down. A short
 * ramp stops the transitions from clicking. */
#ifdef _WIN32
typedef enum _AVRT_PRIORITY {
    AVRT_PRIORITY_LOW = -1,
    AVRT_PRIORITY_NORMAL = 0,
    AVRT_PRIORITY_HIGH = 1,
    AVRT_PRIORITY_CRITICAL = 2
} AVRT_PRIORITY;
typedef HANDLE (WINAPI *pfnAvSetMmThreadCharacteristicsW)(LPCWSTR, LPDWORD);
typedef BOOL (WINAPI *pfnAvRevertMmThreadCharacteristics)(HANDLE);
typedef BOOL (WINAPI *pfnAvSetMmThreadPriority)(HANDLE, AVRT_PRIORITY);
static pfnAvSetMmThreadCharacteristicsW s_AvSetMmThreadCharacteristicsW = NULL;
static pfnAvRevertMmThreadCharacteristics s_AvRevertMmThreadCharacteristics = NULL;
static pfnAvSetMmThreadPriority s_AvSetMmThreadPriority = NULL;
static int s_avrt_loaded = 0;

static void init_avrt_symbols(void) {
    if (s_avrt_loaded) return;
    s_avrt_loaded = 1;
    HMODULE hAvrt = LoadLibraryA("avrt.dll");
    if (hAvrt) {
        s_AvSetMmThreadCharacteristicsW = (pfnAvSetMmThreadCharacteristicsW)(void(*)(void))GetProcAddress(hAvrt, "AvSetMmThreadCharacteristicsW");
        s_AvRevertMmThreadCharacteristics = (pfnAvRevertMmThreadCharacteristics)(void(*)(void))GetProcAddress(hAvrt, "AvRevertMmThreadCharacteristics");
        s_AvSetMmThreadPriority = (pfnAvSetMmThreadPriority)(void(*)(void))GetProcAddress(hAvrt, "AvSetMmThreadPriority");
    }
}
#endif

#ifdef B4S_ANDROID
void b4s_thread_placed(const char *name); /* b4s/thread_placement.c */
#endif
/* B4S, 2026-12-06 (docs/research/thread-budget.md): with B4S_AUDIO_LEAN=1 or B4S_THREAD_BUDGET=1 a feeder names
 * itself bb:AudioFeed<port> (it inherited the name of the thread that opened the port, SDLThread: the thread
 * tables mixed it with the game's main thread) and registers, so it gets the sound threads' nice value
 * (B4S_AUDIO_NICE, -10) instead of -4. With B4S_AUDIO_LEAN=1 a feeder that found the device queue at its target
 * sleeps B4S_AUDIO_FEED_MS (default 8) ms instead of 4: the device takes 960 frames every 20 ms and the target
 * keeps two of those plus a period queued, so a wake every 8 ms still tops it up 2.5 times per pull (three
 * feeders: ~750 wakes a second before, ~400 after). Below the target (the game late, a fresh start) it stays 4 ms.
 * The samples are the same: only when the feeder moves them changes. */
static int feeder_lean(void) {
    static int lean=-1;
    if (lean<0) { const char *e=getenv("B4S_AUDIO_LEAN"); lean=e && e[0]=='1'; }
    return lean;
}
static void *feeder_main(void *arg) {
    Port *p=(Port *)arg;
#ifdef _WIN32
    __try {
#endif
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL);
    const int lean=feeder_lean();
    uint64_t full_sleep_ns=4*1000000u;
    if (lean) {
        const char *ms=getenv("B4S_AUDIO_FEED_MS");
        long value=ms && *ms ? strtol(ms,NULL,10) : 8;
        if (value<1) value=1;
        if (value>15) value=15;
        full_sleep_ns=(uint64_t)value*1000000u;
    }
#ifdef B4S_ANDROID
    {
        const char *budget=getenv("B4S_THREAD_BUDGET");
        if (lean || (budget && budget[0]=='1')) {
            char name[16];
            snprintf(name,sizeof name,"bb:AudioFeed%d",(int)(p-ports));
            pthread_setname_np(pthread_self(),name);
            b4s_thread_placed(name);
        }
    }
#endif
#ifdef _WIN32
    init_avrt_symbols();
    const char *mmcss_status = "unavailable";
    p->mmcss_handle = NULL;
    p->mmcss_task_idx = 0;
    if (s_AvSetMmThreadCharacteristicsW) {
        p->mmcss_handle = s_AvSetMmThreadCharacteristicsW(L"Pro Audio", &p->mmcss_task_idx);
        if (p->mmcss_handle) {
            mmcss_status = "ok";
            if (s_AvSetMmThreadPriority) s_AvSetMmThreadPriority(p->mmcss_handle, AVRT_PRIORITY_CRITICAL);
        } else {
            fprintf(stderr, "[PRIORITY] Warning: AvSetMmThreadCharacteristicsW failed (%lu)\n", GetLastError());
            mmcss_status = "failed";
        }
    }
    if (!p->mmcss_handle) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    }
    fprintf(stderr, "[PRIORITY] thread_audio=%s mmcss=%s\n", p->mmcss_handle ? "pro_audio" : "time_critical", mmcss_status);
#endif
    float *mix=(float *)malloc(FEEDER_MAX_FRAMES*2*sizeof(float));
    if (!mix) return NULL;
    /* B4S: frames the device takes from the stream per pull (SDL's AAudio backend: 960, 20 ms;
     * up to two pulls back to back). 0 when unknown: the queue target and silence rule below
     * stay as they were. B4S, 2026-12-11: kept in the port, b4s_audio_background updates it at a resume. */
    {
        pthread_mutex_lock(&p->lock);
        SDL_AudioStream *s=p->stream;
        pthread_mutex_unlock(&p->lock);
        const int frames=device_pull_frames(s,NULL);
        pthread_mutex_lock(&p->lock);
        p->device_frames=p->device_frames_open=frames;
        pthread_mutex_unlock(&p->lock);
    }
    for (;;) {
        char note[1024];
        note[0]='\0';
        pthread_mutex_lock(&p->lock);
        int stop=p->feeder_stop;
        SDL_AudioStream *stream=p->stream;
        int period=p->frames>0 ? p->frames : 256;
        const int device_frames=p->device_frames;
        const int target=feeder_target(p);
        const uint64_t wake_ns=now_ns();
        const uint64_t since_wake_ns=p->last_wake_ns ? wake_ns-p->last_wake_ns : 0;
        if (since_wake_ns>p->wake_gap_max_ns) p->wake_gap_max_ns=since_wake_ns;
        if (!p->device_paused) p->active_ns+=since_wake_ns;
        p->last_wake_ns=wake_ns;
        int need=0, queued=0;
        if (stream && !stop) {
            queued=SDL_GetAudioStreamQueued(stream)/(2*(int)sizeof(float));
            need=target-queued;
            if (need<0) need=0;
            if (need>FEEDER_MAX_FRAMES) need=FEEDER_MAX_FRAMES;
            if (p->stats && device_frames && queued<device_frames) ++p->stat_low;
            /* B4S, 2026-12-11: what the latency guard's line reports as "before it" */
            if (!p->device_paused && device_frames && queued<device_frames) ++p->since_low;
            if (!p->device_paused && !queued) ++p->since_empty;
        }
        /* B4S: an empty ring is an underrun (silence, then a new prefill) only when the queue
         * can no longer cover the next pull and a period; above that the feeder waits for the
         * game's next buffer instead of padding a queue that still has audio. */
        const int floor_frames=device_frames ? device_frames+period : target;
        /* Wait until initial prefill cushion exists before starting playback;
         * once primed, play continuously as long as audio is available. */
        if (!p->primed && p->ring_avail >= p->prefill_frames) {
            p->primed = 1;
        }
        if (stream && !stop) latency_guard(p,queued,device_frames,wake_ns,since_wake_ns,note,sizeof note); /* B4S, 2026-12-11 */
        int produced=0;
        /* One feeder owns the movie ring (normally port 0). Mixing here, after the port ring
         * sample is chosen, keeps the movie independent from sceAudioOutOutput's cadence and
         * silence writes; either source may be empty without disturbing the other. */
        pthread_mutex_lock(&s_movie_lock);
        const int movie_here = (s_movie_port >= 0 && p == &ports[s_movie_port] && need > 0);
        for (int i=0;i<need;++i) {
            float l, r;
            if (p->primed && p->ring_avail > 0) {
                uint32_t rp=p->ring_read;
                l=p->ring[rp*2+0]; r=p->ring[rp*2+1];
                p->ring_read=(rp+1)%AUDIO_RING_FRAMES;
                --p->ring_avail;
                if (p->silent) { p->silent=0; p->fade_pos=0; }
                if (p->xfade_pos<p->xfade_len) { /* B4S: the latency guard's splice (latency_guard) */
                    const float g=(float)(p->xfade_pos+1)/(float)(p->xfade_len+1);
                    l=p->xfade[p->xfade_pos*2]*(1.0f-g)+l*g;
                    r=p->xfade[p->xfade_pos*2+1]*(1.0f-g)+r*g;
                    ++p->xfade_pos;
                }
                if (p->fade_pos<FADE_FRAMES) {
                    float g=(float)p->fade_pos/(float)FADE_FRAMES;
                    l*=g; r*=g; ++p->fade_pos;
                }
            } else {
                if (p->primed && queued+i>=floor_frames) break; /* B4S: see floor_frames */
                p->xfade_pos=p->xfade_len; /* a gap ends a splice */
                if (p->ring_avail == 0) {
                    p->primed = 0;
                }
                if (!p->silent) {
                    p->silent=1; p->fade_pos=0;
                    p->fade_l=p->last_l; p->fade_r=p->last_r;
                    ++p->underruns;
                }
                if (p->fade_pos<FADE_FRAMES) {
                    float g=1.0f-(float)p->fade_pos/(float)FADE_FRAMES;
                    l=p->fade_l*g; r=p->fade_r*g; ++p->fade_pos;
                } else {
                    l=r=0.0f;
                }
            }
            if (movie_here && s_movie_avail > 0) {
                const uint32_t mr=s_movie_read;
                l+=s_movie_ring[mr*2+0];
                r+=s_movie_ring[mr*2+1];
                s_movie_read=(mr+1)%MOVIE_RING_FRAMES;
                --s_movie_avail;
                l = audio_soft_limit(l);
                r = audio_soft_limit(r);
            }
            p->last_l=l; p->last_r=r;
            mix[i*2+0]=l; mix[i*2+1]=r;
            produced=i+1;
        }
        pthread_mutex_unlock(&s_movie_lock);
        if (produced>0 && stream) p->put_frames+=(uint64_t)produced; /* put just below (the latency guard's accounting) */
        pthread_mutex_unlock(&p->lock);
        if (note[0]) { fputs(note,stdout); fflush(stdout); }
        if (stop) break;
        if (produced>0 && stream) SDL_PutAudioStreamData(stream,mix,produced*2*(int)sizeof(float));
        /* B4S_AUDIO_LEAN: the longer sleep only once the queue reached its target (see feeder_lean). */
        compat_sleep_ns(lean && stream && queued+produced>=target ? full_sleep_ns : 4*1000000u);
    }
#ifdef _WIN32
    if (p->mmcss_handle && s_AvRevertMmThreadCharacteristics) {
        s_AvRevertMmThreadCharacteristics(p->mmcss_handle);
        p->mmcss_handle = NULL;
    }
#endif
    free(mix);
#ifdef _WIN32
    } __except(fatal_exception(GetExceptionInformation())) {
    }
#endif
    return NULL;
}

static ABI int32_t audio_init(void) {
    LOG_INFO("audio", "Audio subsystem initializing (sceAudioOutInit)");
    pthread_mutex_lock(&table_lock);
    int32_t r=initialized ? ERR_ALREADY_INIT : 0;
    initialized=1;
    pthread_mutex_unlock(&table_lock);
    return r;
}
static ABI int32_t audio_open(int32_t user, int32_t type, int32_t index, uint32_t length, uint32_t freq, uint32_t param) {
    (void)user; (void)index;
    if (!initialized) return ERR_NOT_INIT;
    if (!length || length>2048 || (length & 0xff)) return ERR_INVALID_SIZE;
    if (freq!=48000) return ERR_INVALID_FREQ;
    uint32_t format=param & 0xff;
    if (format>7) return ERR_INVALID_FORMAT;
    int first, last;
    if (!port_range(type,&first,&last)) return ERR_INVALID_TYPE;
    static const int channels[8]={1,2,8,1,2,8,8,8};
    pthread_mutex_lock(&table_lock);
    int id=-1;
    for (int i=first;i<=last;++i) if (!ports[i].used) { id=i; break; }
    if (id<0) { pthread_mutex_unlock(&table_lock); return ERR_PORT_FULL; }
    Port *p=&ports[id];
    memset(p,0,sizeof(*p));
    pthread_mutex_init(&p->lock,NULL);
    p->used=1; p->type=type; p->channels=channels[format]; p->is_float=format>=3 && format!=6;
    p->sample_bytes=p->is_float ? 4 : 2; p->frames=(int)length; p->std_layout=format>=6;
    /* Responsive low-latency prefill: 50 ms default for crisp instant audio reaction.
     * BB_AUDIO_PREFILL_MS overrides; capped at 120 ms to prevent perceptible delay. */
    {
        const char *ms=getenv("BB_AUDIO_PREFILL_MS");
        long value=ms ? strtol(ms,NULL,10) : 50;
        if (value<0) value=0;
        if (value>120) value=120;
        p->prefill_frames=(uint32_t)((uint64_t)value*48000u/1000u);
    }
    for (int c=0;c<8;++c) p->volume[c]=VOLUME_0DB;
    p->limiter_gain = 1.0f;
    p->open_ns = now_ns(); /* B4S, 2026-12-11: the latency guard's line */
    if (sdl_audio()) {
        SDL_AudioSpec spec={SDL_AUDIO_F32, 2, 48000};
        p->stream=SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,NULL,NULL);
        if (p->stream) {
            SDL_ResumeAudioStreamDevice(p->stream);
            p->feeder_stop=0;
            pthread_mutex_lock(&s_movie_lock);
            if (s_movie_port < 0) s_movie_port = id; /* exactly one feeder mixes movie audio */
            pthread_mutex_unlock(&s_movie_lock);
            p->feeder_running=pthread_create(&p->feeder,NULL,feeder_main,p)==0;
            if (!p->feeder_running)
                fprintf(stderr,"Runtime: audio feeder thread failed; port %d pushes directly\n",id);
        }
        else fprintf(stderr,"Runtime: SDL audio stream failed (%s); port %d uses the timer sink\n",SDL_GetError(),id);
    }
    LOG_INFO("audio", "Audio port %d opened (handle=0x%08x, type=%d, ch=%d, rate=%u, frames=%d)",
             id, (type<<16) | id | 0x20000000, type, p->channels, freq, p->frames);
    p->stats=getenv("BB_AUDIO_STATS")!=NULL;
    const char *dump=getenv("BB_AUDIO_DUMP");
    if (dump) {
        char path[4096];
        snprintf(path,sizeof(path),"%s.port%d.2ch.f32",dump,id);
        p->dump=fopen(path,"wb");
    }
    ++ports_opened;
    pthread_mutex_unlock(&table_lock);
    return (type<<16) | id | 0x20000000;
}
static ABI int32_t audio_close(int32_t handle) {
    pthread_mutex_lock(&table_lock);
    int32_t error=0;
    Port *p=port_of(handle,&error);
    if (p) {
        pthread_mutex_lock(&p->lock);
        p->used=0;
        p->feeder_stop=1;
        SDL_AudioStream *stream=p->stream;
        p->stream=NULL;
        int running=p->feeder_running;
        p->feeder_running=0;
        FILE *dump=p->dump;
        p->dump=NULL;
        pthread_mutex_unlock(&p->lock);
        if (running) pthread_join(p->feeder,NULL); /* the feeder is the stream's last user */
#ifdef _WIN32
        if (p->mmcss_handle && s_AvRevertMmThreadCharacteristics) {
            s_AvRevertMmThreadCharacteristics(p->mmcss_handle);
            p->mmcss_handle = NULL;
        }
#endif
        if (dump) fclose(dump);
        if (stream) SDL_DestroyAudioStream(stream);
        pthread_mutex_lock(&s_movie_lock);
        if (s_movie_port == (int)(p - ports)) {
            s_movie_active=0;
            s_movie_last_write_ns=0;
            s_movie_read=s_movie_write=s_movie_avail=0;
            s_movie_port=-1;
        }
        pthread_mutex_unlock(&s_movie_lock);
        LOG_INFO("audio", "Audio port %d closed", (int)(p - ports));
    }
    pthread_mutex_unlock(&table_lock);
    return p ? 0 : error;
}
/* B4S, 2026-12-07: a stall of the game's sound thread longer than 8 periods (42.7 ms: preempted on a busy or
 * throttled core, a slow render) restarted the port's cadence at "now", so the frames the device played meanwhile
 * were never made up: the ring's cushion (BB_AUDIO_PREFILL_MS, 50 ms) stayed that much lower for good, and the next
 * small delay ran it dry. An underrun then plays a fade, silence and a new prefill (>= 50 ms of gap): one long stall
 * became a dropout later, and on a phone that stalls often, crackling. Now the restarted cadence starts as many
 * whole periods in the past as the ring is short of its prefill, and that many calls return at once: the game
 * renders the cushion back (at most the prefill, 120 ms at most: the latency never grows past what the prefill set;
 * stalls up to 8 periods were already caught up this way). Only for ports with a feeder (a device).
 * B4S_AUDIO_REFILL=0: the old restart. BB_AUDIO_STATS counts them ("cushion refilled"). The port lock is held. */
static uint32_t audio_refill_periods(Port *p) {
    static int on=-1;
    if (on<0) { const char *e=getenv("B4S_AUDIO_REFILL"); on=!(e && e[0]=='0'); }
    if (!on || !p->stream || !p->feeder_running || p->ring_avail>=p->prefill_frames || p->frames<=0) return 0;
    const uint32_t periods=(p->prefill_frames-p->ring_avail)/(uint32_t)p->frames;
    if (periods) { ++p->stat_refills; p->stat_refill_frames+=(uint64_t)periods*(uint64_t)p->frames; }
    return periods;
}
/* `pace`: wait for this port's next period. sceAudioOutOutputs waits once for all its ports. */
static int32_t output_port(int32_t handle, const void *data, int pace) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,&error);
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    pthread_mutex_lock(&p->lock);
    size_t samples=(size_t)p->frames*(size_t)p->channels;
    uint64_t period=(uint64_t)p->frames*1000000000u/48000u;
    /* Basara routes its menu/opening music through the main port (type 0) and also opens a
     * type-1 BGM port. AvPlayer's movie soundtrack is already mixed by the feeder, so leaving
     * either game path audible plays the opening song twice. Mute both while the movie owns
     * the soundtrack; the movie ring is mixed after this point and stays audible. */
    const int mute_movie_bgm=(p->type==0 || p->type==1) && movie_audio_active();
    if (data) {
        float stereo[2048 * 2];
        float peak = 0.0f;
        /* B4S: the channel gains, count and sample format once per period instead of per sample
         * (limit_frame writes through p, so they were reloaded and divided for every sample). */
        const int channels = p->channels < 8 ? p->channels : 8;
        const size_t stride = (size_t)p->channels;
        const int is_float = p->is_float;
        float gains[8];
        for (int c=0; c<channels; ++c) gains[c] = (float)p->volume[c] / (float)VOLUME_0DB;
        for (size_t f=0; f<(size_t)p->frames; ++f) {
            float ch[8] = {0.0f};
            for (int c=0; c<channels; ++c) {
                size_t from = f*stride + (size_t)c;
                float val = 0.0f;
                if (is_float) {
                    memcpy(&val, (const char *)data + from * 4, 4);
                } else {
                    int16_t s;
                    memcpy(&s, (const char *)data + from * 2, 2);
                    val = (float)s / 32768.0f;
                }
                ch[c] = mute_movie_bgm ? 0.0f : val * gains[c];
            }
            float L_out = 0.0f, R_out = 0.0f;
            if (p->channels >= 8) {
                /* Downmix 8ch (7.1 surround) to 2ch Stereo:
                 * L_out = L + 0.7071*C + 0.7071*SL + 0.7071*BL
                 * R_out = R + 0.7071*C + 0.7071*SR + 0.7071*BR
                 */
                const float coef = 0.70710678f;
                L_out = ch[0] + ch[2]*coef + ch[4]*coef + ch[6]*coef;
                R_out = ch[1] + ch[2]*coef + ch[5]*coef + ch[7]*coef;
            } else if (p->channels == 2) {
                L_out = ch[0];
                R_out = ch[1];
            } else {
                /* Mono (1 ch) */
                L_out = ch[0];
                R_out = ch[0];
            }
            float frame_sample[2] = { L_out, R_out };
            limit_frame(p, frame_sample, 2);
            stereo[f * 2 + 0] = frame_sample[0];
            stereo[f * 2 + 1] = frame_sample[1];
            float abs_l = fabsf(frame_sample[0]);
            float abs_r = fabsf(frame_sample[1]);
            if (abs_l > peak) peak = abs_l;
            if (abs_r > peak) peak = abs_r;
        }

        size_t out_bytes = (size_t)p->frames * 2 * sizeof(float);
        if (p->dump) fwrite(stereo, 1, out_bytes, p->dump);

        p->call_count++;

        if (p->stats) {
            uint64_t now=now_ns();
            if (!p->stat_start_ns) { p->stat_start_ns=now; p->stat_min_queued=1<<30; }
            else if (now-p->stat_last_ns>p->stat_max_gap_ns) p->stat_max_gap_ns=now-p->stat_last_ns;
            p->stat_last_ns=now; ++p->stat_buffers;
            if (p->stream) {
                int queued=SDL_GetAudioStreamQueued(p->stream);
                if (queued<p->stat_min_queued) p->stat_min_queued=queued;
                if (queued==0) ++p->stat_starved;
            }
            if (now-p->stat_start_ns>=5000000000u) {
                printf("Audio stats port %d: %u buffers/5s (expected %u), max gap %.2f ms, min queued %d bytes, starved %u, underruns %u, queue below a device pull %u, cushion refilled %u (%.0f ms), ring %u frames\n",
                       (int)(p-ports),p->stat_buffers,(unsigned)(5u*48000u/(unsigned)p->frames),p->stat_max_gap_ns/1e6,
                       p->stat_min_queued,p->stat_starved,p->underruns,p->stat_low,p->stat_refills,
                       (double)p->stat_refill_frames/48.0,p->ring_avail);
                p->stat_start_ns=now; p->stat_max_gap_ns=0; p->stat_starved=0; p->stat_buffers=0; p->stat_min_queued=1<<30;
                p->stat_low=0; p->stat_refills=0; p->stat_refill_frames=0;
            }
        }
        if (pace) {
            uint64_t now=now_ns();
            if (!p->next_deadline_ns) p->next_deadline_ns=now; /* start */
            else if (p->refill_owed) --p->refill_owed; /* B4S: the cushion after a stall, at once (above) */
            else if (now>p->next_deadline_ns+8*period) { /* stall: restart cadence (B4S: owing the cushion) */
                ++p->since_restarts; /* B4S, 2026-12-11: the latency guard's line */
                p->refill_owed=audio_refill_periods(p);
                p->next_deadline_ns=now-(uint64_t)p->refill_owed*period;
            } else {
                /* B4S: sleep without the port lock. The feeder takes it every 4 ms to top up the
                 * device queue and used to wait out this sleep (up to a period) each time. */
                const uint64_t deadline=p->next_deadline_ns;
                pthread_mutex_unlock(&p->lock);
                sleep_until(deadline);
                pthread_mutex_lock(&p->lock);
            }
            /* B4S, 2026-12-11: the latency guard's pace (latency_guard): up to +-3 % on the period */
            p->next_deadline_ns+=(uint64_t)((int64_t)period+(int64_t)period*p->pace_ppm/1000000);
        }
        if (p->stream) {
            if (p->feeder_running) {
                /* Hand the period to the feeder thread; cap the queue at AUDIO_MAX_QUEUE_FRAMES
                 * (500 ms) by dropping the oldest frames (newest audio wins) so delay never
                 * accumulates. */
                size_t frames=(size_t)p->frames;
                if (p->ring_avail + frames > AUDIO_MAX_QUEUE_FRAMES) {
                    uint32_t drop = (uint32_t)(p->ring_avail + frames - AUDIO_MAX_QUEUE_FRAMES);
                    p->ring_read = (p->ring_read + drop) % AUDIO_RING_FRAMES;
                    p->ring_avail -= drop;
                }
                for (size_t i=0;i<frames;++i) {
                    uint32_t w=p->ring_write;
                    p->ring[w*2+0]=stereo[i*2+0];
                    p->ring[w*2+1]=stereo[i*2+1];
                    p->ring_write=(w+1)%AUDIO_RING_FRAMES;
                }
                p->ring_avail+=(uint32_t)frames;
                if (!p->device_paused) p->written_frames+=frames; /* B4S, 2026-12-11: the latency guard's line */
            } else {
                int low=2*(int)out_bytes, queued=SDL_GetAudioStreamQueued(p->stream);
                if (queued<(int)out_bytes) {
                    static const float silence[2048*2] = {0};
                    int needed=low-queued<(int)out_bytes ? low-queued : (int)out_bytes;
                    SDL_PutAudioStreamData(p->stream,silence,needed);
                }
                SDL_PutAudioStreamData(p->stream,stereo,(int)out_bytes);
            }
        }
        ++buffers_out;
    }
    p->last_output_us=now_ns()/1000;
    pthread_mutex_unlock(&p->lock);
    return data ? (int32_t)samples : 0;
}
void runtime_audio_catchup_render(const void *data, uint32_t frames) {
    (void)data;
    (void)frames;
    /* Obsolete: Single Sink Rule enforces all guest audio outputs strictly through sceAudioOutOutput */
}
static void movie_downmix(const int16_t *s, uint32_t channels, float *out_l, float *out_r) {
    const float k = 1.0f / 32768.0f;
    const float c = 0.70710678f;
    if (channels >= 8) {
        *out_l = (s[0] + c * (s[2] + s[4] + s[6])) * k;
        *out_r = (s[1] + c * (s[2] + s[5] + s[7])) * k;
    } else if (channels >= 6) {
        *out_l = (s[0] + c * (s[2] + s[4])) * k;
        *out_r = (s[1] + c * (s[2] + s[5])) * k;
    } else if (channels == 2) {
        *out_l = s[0] * k;
        *out_r = s[1] * k;
    } else {
        *out_l = *out_r = s[0] * k;
    }
}
void runtime_audio_play_movie_pcm16(const void *pcm16, uint32_t size_bytes, uint32_t channels, uint32_t sample_rate) {
    if (!pcm16 || !size_bytes || !channels) return;
    static int s_movie_stream_logged = 0;
    if (!s_movie_stream_logged) {
        s_movie_stream_logged = 1;
        LOG_INFO("audio", "Video/Audio stream starting: %u bytes, %u ch, %u Hz", size_bytes, channels, sample_rate);
    }
    if (sample_rate == 0) sample_rate = 48000;
    const uint32_t frames = size_bytes / (channels * (uint32_t)sizeof(int16_t));
    if (!frames) return;

    const int16_t *src = (const int16_t *)pcm16;
    const uint32_t out_frames =
        sample_rate == 48000 ? frames
                             : (uint32_t)((uint64_t)frames * 48000u / sample_rate);
    if (!out_frames) return;

    /* Dedicated movie ring: never ports[0]. sceAudioOutOutput keeps writing its own ring at
     * 5.33 ms cadence (NGS2 silence/game audio); sharing it interleaved the song with silence
     * and made the opening sound chopped. The feeder adds this ring to its output instead. */
    pthread_mutex_lock(&s_movie_lock);
    s_movie_active=1;
    s_movie_last_write_ns=now_ns();
    for (uint32_t f = 0; f < out_frames; ++f) {
        const float src_f = sample_rate == 48000
                                ? (float)f
                                : ((float)f * (float)sample_rate / 48000.0f);
        uint32_t f0 = (uint32_t)src_f;
        if (f0 >= frames) f0 = frames - 1;
        const uint32_t f1 = (f0 + 1 < frames) ? (f0 + 1) : f0;
        const float frac = src_f - (float)f0;

        float l0, r0, l1, r1;
        movie_downmix(src + (size_t)f0 * channels, channels, &l0, &r0);
        movie_downmix(src + (size_t)f1 * channels, channels, &l1, &r1);
        const float l = l0 + frac * (l1 - l0);
        const float r = r0 + frac * (r1 - r0);

        const uint32_t w = s_movie_write;
        s_movie_ring[w * 2 + 0] = l;
        s_movie_ring[w * 2 + 1] = r;
        s_movie_write = (w + 1) % MOVIE_RING_FRAMES;
        if (s_movie_avail < MOVIE_RING_FRAMES) {
            ++s_movie_avail;
        } else {
            s_movie_read = (s_movie_read + 1) % MOVIE_RING_FRAMES; /* drop oldest */
        }
    }
    pthread_mutex_unlock(&s_movie_lock);
}
static ABI int32_t audio_output(int32_t handle, const void *data) { return output_port(handle,data,1); }
typedef struct { int32_t handle; const void *data; } OutputParam;
static ABI int32_t audio_outputs(const OutputParam *params, uint32_t count) {
    if (!params) return ERR_INVALID_POINTER;
    if (!count || count>PORTS) return ERR_PORT_FULL;
    int32_t result=0;
    /* One period per call for all ports (FMOD feeds main and BGM together): pacing every
       port would halve the rate and starve both. */
    for (uint32_t i=0;i<count;++i) { int32_t r=output_port(params[i].handle,params[i].data,i==0); if (r<0) return r; result=r; }
    return result;
}
static ABI int32_t audio_volume(int32_t handle, int32_t flags, const int32_t *volume) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,&error);
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    if (!volume) return ERR_INVALID_POINTER;
    pthread_mutex_lock(&p->lock);
    for (int c=0;c<8;++c) if (flags & (1<<c)) {
        if (volume[c]<0 || volume[c]>VOLUME_0DB) { pthread_mutex_unlock(&p->lock); return ERR_INVALID_VOLUME; }
        p->volume[c]=volume[c];
    }
    pthread_mutex_unlock(&p->lock);
    return 0;
}
static ABI int32_t audio_state(int32_t handle, PortState *state) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,&error);
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    if (!state) return ERR_INVALID_POINTER;
    memset(state,0,sizeof(*state));
    switch (p->type) {
    case 2: case 3: state->output=0x40; state->channel=1; break;          /* headphone */
    case 4: state->output=0x04; state->channel=1; state->volume=127; break; /* pad speaker */
    default: state->output=0x01; state->channel=(uint8_t)(p->channels>2 ? 2 : p->channels); break;
    }
    return 0;
}
static ABI int32_t audio_last_time(int32_t handle, uint64_t *time) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,&error);
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    if (!time) return ERR_INVALID_POINTER;
    *time=p->last_output_us; return 0;
}

static const RuntimeExport exports[]={
    {"sceAudioOutInit",audio_init}, {"sceAudioOutOpen",audio_open}, {"sceAudioOutClose",audio_close},
    {"sceAudioOutOutput",audio_output}, {"sceAudioOutOutputs",audio_outputs},
    {"sceAudioOutSetVolume",audio_volume}, {"sceAudioOutGetPortState",audio_state},
    {"sceAudioOutGetLastOutputTime",audio_last_time},
};
uintptr_t runtime_audio_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_audio_report(void) { printf("Runtime: audio ports opened=%zu, buffers output=%zu\n",ports_opened,buffers_out); }
void runtime_audio_shutdown(void) {
    pthread_mutex_lock(&table_lock);
    for (int i = 0; i < PORTS; ++i) {
        Port *p = &ports[i];
        if (p->used && p->feeder_running) {
            pthread_mutex_lock(&p->lock);
            p->feeder_stop = 1;
            pthread_mutex_unlock(&p->lock);
            pthread_join(p->feeder, NULL);
            p->feeder_running = 0;
            if (p->stream) {
                SDL_DestroyAudioStream(p->stream);
                p->stream = NULL;
            }
        }
    }
    pthread_mutex_unlock(&table_lock);
}
