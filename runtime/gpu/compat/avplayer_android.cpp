// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: libSceAvPlayer on the phone's decoders (NDK MediaExtractor + MediaCodec: hardware
// H.264, AAC). It replaces the PC port's FFmpeg player (shadps4/core/libraries/avplayer) and keeps
// its output contract:
//   - streams in file order; video sizes aligned to 16, stream aspect = width / height
//   - video frames: NV12 in texture memory from the game's allocate_texture (0x100 aligned,
//     pitch aligned to 64, rows past the picture repeat its last row), timestamps in ms from the
//     first frame, in order as decoded (B4S: the game paces them; see VideoOnClock; late ones dropped, SyncOn)
//   - audio: S16 interleaved in buffers from the game's allocate (32 KiB each); the runtime's movie
//     audio (runtime_audio_play_movie_pcm16) gets every chunk on the playback clock (B4S_MOVIE_SOUND)
//   - events StateReady (after AddSource), StatePlay (Start), StateStop (end or Stop)
// The game's allocators and event callback are guest code: they run through FEX
// (b4s_guest_call), on the calling guest thread or on host threads attached to the runtime.
// The title screen's background is a movie: without frames from here the game shows nothing.
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaDataSource.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "b4s_cpu.h"
#include "pkgfs.h"
#include "common/alignment.h"
#include "common/types.h"
#include "core/libraries/avplayer/avplayer.h"
#ifndef B4S_AVPLAYER_STANDALONE
#include "core/libraries/libs.h"
#include "core/memory.h"
#endif

extern "C" {
void runtime_thread_attach_host(const char* name);
int runtime_file_translate(const char* guest, char* out, size_t size);
void runtime_audio_play_movie_pcm16(const void* pcm16, uint32_t size_bytes, uint32_t channels,
                                    uint32_t sample_rate);
void runtime_audio_stop_movie(void);
int runtime_file_movie_skip(void); // B4S_MOVIE_MISSING (pcport/runtime_file.c)
}

namespace Libraries::AvPlayer {

namespace {

using Clock = std::chrono::steady_clock;

constexpr u32 kAudioBufferSize = 8 * sizeof(s32) * 1024; // the PC player's size
constexpr u64 kAudioLeadMs = 200; // audio goes out this far ahead of the clock
constexpr s32 kColorFormatFlexibleYuv420 = 0x7F420888;
constexpr s32 kColorFormatYuv420Planar = 19;
constexpr s32 kPcmEncoding16Bit = 2;
constexpr s32 kPcmEncodingFloat = 4;

bool Trace() {
    static const bool trace = [] {
        const char* env = std::getenv("BB_AVPLAYER_TRACE");
        return !(env && env[0] == '0');
    }();
    return trace;
}

// B4S, 2026-12-01: decoded pictures and sound wait in host memory before they go to the game's
// buffers. The game gives 8 video frames (267 ms of a 29.97 fps movie): with MediaCodec drained
// only into those, a slow stretch (a 400 KB key frame from /sdcard, op_01's meteor flash) left the
// picture late with nothing queued behind it. B4S_AVPLAYER_AHEAD=<frames> (default 16, ~3 MB each)
// is how far the decoder may run ahead on top of the game's frames.
u32 HostVideoFrames() {
    static const u32 frames = [] {
        const char* env = std::getenv("B4S_AVPLAYER_AHEAD");
        return env ? u32(std::clamp(std::atoi(env), 2, 64)) : 16u;
    }();
    return frames;
}
constexpr size_t kHostAudioChunks = 192; // ~4 s of AAC frames; full: the oldest goes (never waits)

// B4S, 2026-12-07: the movie's sound no longer waits for the game to take pictures. One extractor feeds both
// decoders in file order (the event movies interleave ~10 pictures, 333 ms, with 16 AAC frames, 341 ms), and a
// sample waited until its decoder had an input buffer free. The video decoder's input fills whenever the decoded
// pictures wait for the game (16 host + 8 game frames), and uMovie takes one picture per game update: below the
// movie's 29.97 updates a second (a throttled phone in a cutscene) the pictures fall behind, the demuxer stood on the
// next video sample, and the sound behind it was decoded only as fast as the game took pictures. The game's movie
// voice plays in real time, so once the ~1 s ahead was used up it ran dry again and again: crackling, choppy sound.
// Now, while the video decoder's input is full and less than kHoldAudioChunks (~1 s) of decoded sound waits on the
// host, video samples are read into host memory (up to B4S_AVPLAYER_HOLD_MB, default 32 MB, ~24 s of a 10.8 Mbit/s
// event movie; 0: the old way) and fed to the video decoder in order as it takes input, so the demuxer reaches the
// sound behind them. The pictures are unchanged (same samples, same order); BB_AVPLAYER_STATS shows "video held".
constexpr size_t kHoldAudioChunks = 48;
size_t HoldBytes() {
    static const size_t bytes = [] {
        const char* env = std::getenv("B4S_AVPLAYER_HOLD_MB");
        return size_t(env ? std::clamp(std::atoi(env), 0, 256) : 32) << 20;
    }();
    return bytes;
}

// B4S, 2026-12-01: who plays the movie's sound (B4S_MOVIE_SOUND):
//   clock (default): the decoder thread hands each decoded chunk to the runtime's movie audio when
//     the playback clock reaches it. op_01's sound thread (uMovie soundDecodeThread) takes 84 chunks
//     (1.8 s) and then waits on its own voice, which the legacy Ngs2 mixer never drains; with the
//     sound played on the game's pulls it stopped there, and the decoder, which waited for the game
//     to take sound, froze the picture right after the meteor.
//   pull: on the game's GetAudioData (the PC port's way).
//   off: not by the runtime. The default with Razz's Ngs2 graph (B4S_NGS2, default graph): it drains
//     the game's movie voice, so the game keeps pulling (47 chunks a second) and plays the sound itself.
enum class MovieSound { Clock, Pull, Off };
MovieSound MovieSoundMode() {
    static const MovieSound mode = [] {
        const char* env = std::getenv("B4S_MOVIE_SOUND");
        if (env && !std::strcmp(env, "pull")) {
            return MovieSound::Pull;
        }
        if (env && !std::strcmp(env, "off")) {
            return MovieSound::Off;
        }
        if (env && !std::strcmp(env, "clock")) {
            return MovieSound::Clock;
        }
        const char* ngs2 = std::getenv("B4S_NGS2");
        return ngs2 && !std::strcmp(ngs2, "legacy") ? MovieSound::Clock : MovieSound::Off;
    }();
    return mode;
}
constexpr u64 kSoundLateMs = 100; // a chunk this far behind the clock is skipped, not played late
// B4S: a picture goes out up to half a frame early, and the one before it is skipped only once the
// next is more than a frame late. Skipping as soon as the next was due dropped 13 of 30 frames a
// second: the game's 30 fps polls sit right on the movie's 29.97 fps frame times and jitter.
constexpr u64 kVideoEarlyMs = 16;
constexpr u64 kSkipLateMs = 34;

// B4S, 2026-12-01: pictures go out in order, one per call, as soon as they are decoded (no clock
// gate, no skipping); B4S_AVPLAYER_VIDEO=clock for the gate and skipping above. The game paces the
// movie itself (uMovie, v1.02): it keeps a 20-slot ring of copied frames (0xb3d830), prefills 17
// of them and pauses the player (0xb3d6b0), starts its own clock at play (0xb3c660: Resume, base =
// now), fetches one frame per update while the ring has room (0xb3b160) and, per draw (0xb3c800),
// moves on to the first frame not older than its clock once the shown one is 33 ms late. A frame we
// skipped left the ring with 66 ms between frames, so it freed a slot every other frame, the game
// polled ~16 times a second, and every poll found the next frame late again: half rate for good.
bool VideoOnClock() {
    static const bool clock = [] {
        const char* env = std::getenv("B4S_AVPLAYER_VIDEO");
        return env && !std::strcmp(env, "clock");
    }();
    return clock;
}

// B4S, 2026-12-07: the picture kept with the sound when the game updates below the movie's 29.97 a second
// (B4S_AVPLAYER_SYNC, default 1; 0: every picture in order, as before). uMovie (v1.02) ties the two itself: its
// clock is the time since its sceAvPlayerResume, which also starts its movie voice (0xb3c660); per draw it moves on
// to the first frame not older than that clock once the shown one is 33 ms late, else to its newest (0xb3c800); and
// its sound thread takes sound only up to 165 ms past the last picture it fetched (0xb3da40; the picture's time is
// stored by 0xb3b160). It fetches one picture per update: below 29.97 updates (or after a hitch) the pictures fall
// behind its clock and are shown late, one by one, and the voice, held back by them, runs dry again and again
// (the crackle) and goes on later than the clock. Now, when the game fetches, a picture the clock has passed is
// dropped while the one behind it is due too: the game gets the newest picture not later than the clock (at most
// kSyncLateMs late), its sound thread may take sound again, and both move on in real time. The clock (SyncTarget):
// where the game's voice is in a movie with sound (from the game's clock on, in real time, never past the end of
// the sound the game took), the game's clock without sound; never ahead of the game's clock, as a picture ahead of
// it waits in uMovie's ring (dropping against our own clock, which runs ahead of the game's by its prefill, made the
// half rate of B4S_AVPLAYER_VIDEO=clock). Before the game's clock runs (its 17-frame prefill), and with sound
// before the game took any, pictures go out in order. BB_AVPLAYER_STATS: "sync ...".
bool SyncOn() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_AVPLAYER_SYNC");
        return !(env && env[0] == '0');
    }();
    return on;
}
constexpr u64 kSyncLateMs = 34; // uMovie's 33 ms (a frame) + 1: a picture up to this late is kept

// B4S, 2026-12-09 (docs/research/lite-edition-2026-12-09.md, part C): a game without its cutscene movies. The game
// never learns that a movie failed: uMovie (v1.02) turns a failed sceAvPlayerAddSource, like a normal end, into its
// state 9 (0xb3add0, 0xb3b160), closes and goes idle (0xb3ab00, state 10, then 0); its owner, the movie manager
// (0x9874e0), waits in its state 5 for uMovie's "ready" (4) or "playing" (5) with no time limit and polls the skip
// button only later, in state 6 (0x9879a0, 0x987b10): a missing movie hangs the game for good. "Ready" needs a
// prefill (0xb3d6b0): 17 pictures in uMovie's 20-slot ring, one fetched per update, or its movie voice full; a
// player that turns inactive first sends uMovie to state 9 as well, so a valid 1-frame stub movie hangs the same way.
// With B4S_MOVIE_MISSING=skip (the default; runtime_file.c serves the missing file as an empty one, so the game's
// resource loads) such a movie plays as a skip clip: kSkipFrames black 1920x1080 pictures 1001/30 ms apart and as
// much silence (stereo, 48 kHz), through the same queues and events as a movie. The game prefills it, plays it and
// moves on after ~1.2 s, as after a short movie. It takes a movie that is missing or empty, that MediaExtractor
// cannot open, that has no picture or whose picture is shorter than kSkipMinMovieMs (every movie of the game is
// several seconds long, so the full game is unaffected). B4S_MOVIE_MISSING=off: as before (AddSource fails).
constexpr u32 kSkipWidth = 1920, kSkipHeight = 1080, kSkipRate = 48000;
constexpr u32 kSkipFrames = 18;        // uMovie's prefill takes 17, one more after its play
constexpr u64 kSkipMs = u64(kSkipFrames) * 1001 / 30;
constexpr u64 kSkipMinMovieMs = 1000;  // 17 pictures of a 29.97 fps movie: 567 ms
u64 SkipFrameTime(u32 frame) {
    return u64(frame) * 1001 / 30;
}

// B4S, 2026-12-09 (GitHub issue #1; docs/research/lite-edition-2026-12-09.md C7): a video decoder that gives no picture. On
// a POCO F4 (Snapdragon 870, Android 13) the phone's decoder for op_01.mp4 was made, configured and started without an
// error and the sound came, but no picture ever did (no "video WxH" line in 24 and 36 s of two logs); as with a missing
// movie (above) uMovie never got its 17 pictures, the movie manager waited for good and the title stayed black. The loop
// also took a decoder's error for "try again" (a negative code) or for a buffer index (AMEDIACODEC_ERROR_INSUFFICIENT_
// RESOURCE 1100 and _RECLAIMED 1101 are positive). With B4S_MOVIE_WATCHDOG=on (the default; off: no recovery, as before)
// a video decoder that cannot be started, reports an error, ends its stream without a picture or gives no picture within
// WatchdogMs() of running time gives way: first to the software decoder for the stream's type (by name; every movie of the
// game is H.264 High 4.2, 1920x1080, so c2.android.avc.decoder), then to the skip clip, so the game moves on. One log line
// per step names the decoder, the reason and what comes next. B4S_MOVIE_DECODER=sw starts with the software decoder.
bool WatchdogOn() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_MOVIE_WATCHDOG");
        return !(env && (!std::strcmp(env, "off") || env[0] == '0'));
    }();
    return on;
}
// The limit counts the decoder thread's running time since the decoder started: paused time is left out and a spell over
// kWatchdogStepNs between two turns of its loop (a frozen or suspended process) counts as kWatchdogStepNs. A working
// decoder gives its first picture after the first key frame and the reorder depth (at most 4 frames at 1080p, level
// 4.2): about 0.1-0.3 s on phones (an estimate; in the working Snapdragon 870 log of 2026-12-09 its format line comes
// right after the sound's), a software decoder on a slow phone < 0.5 s; the first samples to read are at most 2 MB (the
// largest of the 153 movies; op_01's first is 100 KB), < 0.3 s from /sdcard. 2.5 s is ~5x that, and a failing movie
// costs ~2.5 s (the system's decoder) + ~2.5 s (the software one) of black before the skip clip.
// B4S_MOVIE_WATCHDOG_MS=<ms> (500-30000) sets it.
u64 WatchdogMs() {
    static const u64 ms = [] {
        const char* env = std::getenv("B4S_MOVIE_WATCHDOG_MS");
        return env ? u64(std::clamp(std::atoi(env), 500, 30000)) : u64(2500);
    }();
    return ms;
}
constexpr u64 kWatchdogStepNs = 50'000'000;
bool SoftwareVideoFirst() {
    static const bool sw = [] {
        const char* env = std::getenv("B4S_MOVIE_DECODER");
        return env && (!std::strcmp(env, "sw") || !std::strcmp(env, "software"));
    }();
    return sw;
}
// The software video decoders by type (the media APEX's Codec2 ones, then the older OMX names), tried in order.
struct SoftwareDecoders {
    const char* mime;
    const char* names[2];
};
constexpr SoftwareDecoders kSoftwareVideoDecoders[] = {
    {"video/avc", {"c2.android.avc.decoder", "OMX.google.h264.decoder"}},
    {"video/hevc", {"c2.android.hevc.decoder", "OMX.google.hevc.decoder"}},
    {"video/x-vnd.on2.vp9", {"c2.android.vp9.decoder", "OMX.google.vp9.decoder"}},
    {"video/x-vnd.on2.vp8", {"c2.android.vp8.decoder", "OMX.google.vp8.decoder"}},
    {"video/av01", {"c2.android.av1.decoder", nullptr}},
    {"video/mp4v-es", {"c2.android.mpeg4.decoder", "OMX.google.mpeg4.decoder"}},
};
// A dequeue result that is neither a buffer nor "try again later", "output format changed" or "output buffers changed":
// the codec failed (the NDK's translate_error gives the two resource errors as positive codes).
bool CodecFailed(ssize_t r) {
    return r == AMEDIACODEC_ERROR_INSUFFICIENT_RESOURCE || r == AMEDIACODEC_ERROR_RECLAIMED ||
           (r < 0 && r != AMEDIACODEC_INFO_TRY_AGAIN_LATER && r != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED &&
            r != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED);
}
// B4S, 2026-12-09: the decoders open in all players (b4s_avplayer_shutdown waits for them; the PC test counts them), and
// the watchdog's steps so far (the PC test).
std::atomic<int> g_live_codecs{0};
std::atomic<u32> g_watchdog_retries{0}, g_watchdog_skips{0};
enum class VideoStage { System, Software, SkipClip };
struct VideoDecoder {
    AMediaCodec* codec = nullptr;
    std::string name;
    VideoStage stage = VideoStage::System;
    u32 pictures = 0;            // pictures out of this decoder (repeats dropped after a restart too)
    u64 run_ns = 0, last_ns = 0; // its running time so far (WatchdogMs), the last turn of the loop
};

// B4S: BB_AVPLAYER_STATS=1: once a second while a movie plays, the decoder's and the delivery's
// numbers (frames, the slowest step of each kind, queue depths, late or dropped frames and how far
// picture and sound are from the playback clock).
bool StatsOn() {
    static const bool on = [] {
        const char* env = std::getenv("BB_AVPLAYER_STATS");
        return env && env[0] == '1';
    }();
    return on;
}
struct Stats {
    std::atomic<u32> decoded{0}, delivered{0}, dropped{0}, late{0}, audio_chunks{0}, audio_delivered{0};
    std::atomic<u32> sound_played{0}, sound_skipped{0}, audio_overflow{0};
    std::atomic<u32> audio_empty{0}, audio_early{0}; // B4S: GetAudioData calls that found nothing / only later sound
    std::atomic<u32> held{0}, held_max{0};          // B4S: video samples held on the host (HoldBytes)
    std::atomic<u32> sync_dropped{0}, sync_dropped_host{0}; // B4S (SyncOn): its part of `dropped`; before the copy
    std::atomic<s64> sync_lag_ms{0}, sync_worst_ms{0};      // B4S (SyncOn): picture handed - the clock
    std::atomic<u32> polls{0}, poll_bursts{0}, polls_early{0}, polls_empty{0};
    std::atomic<u64> last_poll_ns{0}, poll_gap_max_ns{0};
    std::atomic<s32> poll_tid{0};
    u64 poll_cpu_ticks = 0; // ReportStats only
    std::atomic<u32> input_full_video{0}, input_full_audio{0};
    std::atomic<u64> copy_ns{0}, copy_max_ns{0}, read_max_ns{0}, out_gap_max_ns{0}, late_max_ms{0};
    std::atomic<s64> video_drift_ms{0}, audio_lead_ms{0};
    std::atomic<u32> host_max{0}, guest_ready_min{~0u};
    static void Max(std::atomic<u64>& a, u64 v) {
        for (u64 cur = a.load(std::memory_order_relaxed); v > cur && !a.compare_exchange_weak(cur, v);) {
        }
    }
};
u64 NowNs() {
    return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

template <typename... Args>
u64 GuestCall(const void* fn, Args... args) {
    u64 a[6] = {u64(args)...};
    return b4s_guest_call(reinterpret_cast<u64>(fn), a[0], a[1], a[2], a[3], a[4], a[5]);
}

// MediaImage2 (frameworks/native/include/media/hardware/VideoAPI.h): the "image-data" of a
// flexible YUV output format.
struct MediaImage2 {
    u32 type, num_planes, width, height, bit_depth, bit_depth_allocated;
    struct {
        u32 offset;
        s32 col_inc, row_inc;
        u32 horiz_subsampling, vert_subsampling;
    } plane[4];
};

struct YuvLayout {
    u32 y_offset = 0, u_offset = 0, v_offset = 0;
    s32 y_row = 0, uv_row = 0, uv_col = 2;
    u32 crop_left = 0, crop_top = 0, width = 0, height = 0;
};

struct Track {
    s32 index;
    std::string mime;
    AvPlayerStreamInfo info{};
    bool enabled = false;
};

struct VideoFrame {
    u8* data;
    u64 timestamp;
};

struct AudioChunk {
    u8* data;
    u32 size;
    u64 timestamp;
};

class Player : public std::enable_shared_from_this<Player> {
public:
    AvPlayerInitData init{};
    std::string path;
    u32 max_video_buffers = 2;

    std::mutex mutex;
    std::condition_variable cv;
    int fd = -1;
    AMediaExtractor* extractor = nullptr;
    AMediaDataSource* source = nullptr; // B4S: a movie read from the game's .pkg files (b4s/pkgfs.c)
    std::vector<Track> tracks;
    u64 duration_ms = 0;

    std::atomic<bool> active{false}, closed{false}, started{false}, paused{false},
        looping{false}, stop{false};
    bool skip_clip = false; // B4S (B4S_MOVIE_MISSING=skip): the skip clip in place of the file (UseSkipClip)
    AvPlayerAvSyncMode sync_mode = AvPlayerAvSyncMode::Default;

    // Video: sizes of the stream (picture) and of the guest frames.
    u32 picture_width = 0, picture_height = 0, frame_width = 0, frame_height = 0, pitch = 0;
    std::vector<u8*> video_all, video_free;
    std::deque<VideoFrame> video_ready;
    std::optional<u8*> video_current;

    std::vector<u8*> audio_all, audio_free;
    std::deque<AudioChunk> audio_ready;
    std::optional<u8*> audio_current;
    u32 audio_channels = 2, audio_rate = 48000;

    // B4S: decoded but not yet in a game buffer (HostVideoFrames, kHostAudioChunks). Touched by the
    // decoder thread only, apart from the sizes read for the stats.
    struct HostFrame {
        u32 index;
        u64 timestamp;
    };
    struct HostAudio {
        std::vector<u8> pcm;
        u64 timestamp;
    };
    std::vector<std::vector<u8>> host_video;
    std::vector<u32> host_video_free;
    std::deque<HostFrame> host_video_ready;
    std::deque<HostAudio> host_audio;
    std::deque<HostAudio> host_sound; // MovieSound::Clock: decoded, not yet played (decoder thread only)
    // B4S: video samples read ahead of the video decoder's input (HoldBytes; decoder thread only).
    struct HeldSample {
        std::vector<u8> data;
        u64 time_us;
    };
    std::deque<HeldSample> held_video;
    size_t held_bytes = 0;
    // B4S (SyncOn; under mutex): uMovie's clock and its movie voice, as they run here.
    bool game_clock = false;           // the game started its clock (its first Resume)
    u64 game_clock_base = 0;           // our clock then: the game's clock = CurrentTime() - this
    bool sound_taken = false;          // the game took sound (GetAudioData)
    u64 sound_head = 0, sound_end = 0; // where its voice is, the end of the sound it took (movie ms)
    u64 sound_at = 0;                  // our clock at the last AdvanceSound
    Stats stats;
    u64 stats_window_ns = 0, last_video_out_ns = 0;

    Clock::time_point start_time{};
    Clock::time_point pause_start{};
    Clock::duration paused_for{};
    std::thread decoder;

    ~Player() {
        if (extractor) {
            AMediaExtractor_delete(extractor);
        }
        if (source) {
            AMediaDataSource_delete(source);
        }
        if (fd >= 0) {
            close(fd);
        }
    }

    const Track* VideoTrack() const {
        for (const auto& t : tracks) {
            if (t.enabled && t.info.type == AvPlayerStreamType::Video) {
                return &t;
            }
        }
        return nullptr;
    }
    const Track* AudioTrack() const {
        for (const auto& t : tracks) {
            if (t.enabled && t.info.type == AvPlayerStreamType::Audio) {
                return &t;
            }
        }
        return nullptr;
    }

    // Playback clock in ms (0 before Start, the duration once over).
    u64 CurrentTime() {
        if (!started) {
            return 0;
        }
        if (!active) {
            return duration_ms;
        }
        const auto now = paused ? pause_start : Clock::now();
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - start_time - paused_for)
                .count();
        return ms > 0 ? u64(ms) : 0;
    }

    void Emit(AvPlayerEvents event) {
        if (closed || !init.event_replacement.event_callback) {
            return;
        }
        GuestCall(reinterpret_cast<const void*>(init.event_replacement.event_callback),
                  init.event_replacement.object_ptr, u32(event), 0, 0);
        if (Trace()) {
            std::printf("[AvPlayer] %s: event 0x%x\n", path.c_str(), u32(event));
        }
    }

    // `body` on a host thread that may call guest code.
    template <typename F>
    void OnHostThread(const char* name, F body) {
        std::thread([self = shared_from_this(), name, body] {
            runtime_thread_attach_host(name);
            body(*self);
            b4s_cpu_thread_exit();
        }).detach();
    }

    // B4S, 2026-12-09 (watchdog; decoder thread only): the first failure each decoder reported (its code, the call).
    struct CodecError {
        ssize_t code = 0;
        const char* at = nullptr;
    };
    CodecError video_error, audio_error;
    void NoteCodecError(bool video, ssize_t code, const char* at) {
        CodecError& e = video ? video_error : audio_error;
        if (!e.at) {
            e = {code, at};
        }
    }

    void DecodeThread();
    void UseSkipClip(const char* why); // B4S: the skip clip's streams in place of the file's
    void SkipThread();                 // B4S: the skip clip's pictures and sound, on the decoder thread
    u64 PlaySkipClip(u64 picture_from, u64 sound_from); // B4S: SkipThread's body (also the watchdog's last step)
    bool NextVideoDecoder(VideoDecoder& video, const Track& track, const char* why); // B4S (watchdog)
    void RestartClock();                                                            // B4S (watchdog)
    // B4S: host queues into the game's free buffers (the decoder thread). A picture that is already
    // due behind another due picture is skipped here (no copy).
    void PromoteVideo();
    void PromoteAudio();
    void PlaySound();
    void ReportStats(bool force);
    bool HoldVideoSample(bool sound_running);
    bool FeedHeldVideo(AMediaCodec* vcodec);
    bool SyncActive() const {
        return SyncOn() && !VideoOnClock() && sync_mode == AvPlayerAvSyncMode::Default;
    }
    void AdvanceSound(u64 now);
    std::optional<u64> SyncTarget(u64 now);
};

// B4S (SyncOn), mutex held: the game's movie voice up to `now` (our clock). It plays from the game's clock on, in
// real time, and stops where the sound the game took ends (a dry streaming voice writes silence and goes on from
// there, ngs2_run_sampler). Our clock stands while paused, as the game pauses its voice with the player.
void Player::AdvanceSound(u64 now) {
    if (sound_taken && game_clock && now > sound_at) {
        sound_head = std::min(sound_head + (now - sound_at), sound_end);
    }
    sound_at = std::max(sound_at, now);
}

// B4S (SyncOn), mutex held: the movie time the pictures should have reached at `now` (our clock): where the game's
// voice is, or the game's clock in a movie without sound; none before the game's clock runs or, with sound, before
// the game took any.
std::optional<u64> Player::SyncTarget(u64 now) {
    if (!game_clock) {
        return std::nullopt;
    }
    const u64 game = now > game_clock_base ? now - game_clock_base : 0;
    if (audio_all.empty()) {
        return game;
    }
    AdvanceSound(now);
    if (!sound_taken) {
        return std::nullopt;
    }
    return std::min(sound_head, game);
}

// B4S (HoldBytes): the extractor's current sample, a video one whose decoder has no input buffer free, into
// held_video, while the sound runs low; false: it stays where it is (the demuxer waits, as before).
bool Player::HoldVideoSample(bool sound_running) {
    if (!sound_running || !HoldBytes()) {
        return false;
    }
    {
        std::scoped_lock lock{mutex};
        if (host_audio.size() >= kHoldAudioChunks) {
            return false;
        }
    }
    const ssize_t size = AMediaExtractor_getSampleSize(extractor);
    if (size < 0 || held_bytes + size_t(size) > HoldBytes()) {
        return false;
    }
    HeldSample sample{std::vector<u8>(size_t(size)),
                      u64(std::max<s64>(AMediaExtractor_getSampleTime(extractor), 0))};
    const ssize_t n = size ? AMediaExtractor_readSampleData(extractor, sample.data.data(), sample.data.size()) : 0;
    sample.data.resize(size_t(std::max<ssize_t>(n, 0)));
    held_bytes += sample.data.size();
    held_video.push_back(std::move(sample));
    AMediaExtractor_advance(extractor);
    const u32 depth = u32(held_video.size());
    stats.held.fetch_add(1, std::memory_order_relaxed);
    if (depth > stats.held_max.load(std::memory_order_relaxed)) {
        stats.held_max.store(depth, std::memory_order_relaxed);
    }
    return true;
}

// B4S (HoldBytes): held video samples into the video decoder, oldest first, while it has input buffers free.
bool Player::FeedHeldVideo(AMediaCodec* vcodec) {
    bool fed = false;
    while (vcodec && !held_video.empty()) {
        const ssize_t in = AMediaCodec_dequeueInputBuffer(vcodec, 0);
        if (CodecFailed(in)) {
            NoteCodecError(true, in, "dequeueInputBuffer"); // B4S (watchdog)
            break;
        }
        if (in < 0) {
            break;
        }
        size_t capacity = 0;
        u8* buffer = AMediaCodec_getInputBuffer(vcodec, size_t(in), &capacity);
        const HeldSample& sample = held_video.front();
        const size_t n = buffer ? std::min(capacity, sample.data.size()) : 0;
        if (n) {
            std::memcpy(buffer, sample.data.data(), n);
        }
        if (const media_status_t rc = AMediaCodec_queueInputBuffer(vcodec, size_t(in), 0, n, sample.time_us, 0);
            rc != AMEDIA_OK) {
            NoteCodecError(true, rc, "queueInputBuffer");
        }
        held_bytes -= sample.data.size();
        held_video.pop_front();
        fed = true;
    }
    return fed;
}

void Player::PromoteVideo() {
    for (;;) {
        u8* frame;
        HostFrame hf;
        {
            std::scoped_lock lock{mutex};
            if (host_video_ready.empty() || video_free.empty()) {
                return;
            }
            const u64 now = CurrentTime();
            while (VideoOnClock() && sync_mode == AvPlayerAvSyncMode::Default && host_video_ready.size() >= 2 &&
                   host_video_ready[1].timestamp + kSkipLateMs <= now) {
                host_video_free.push_back(host_video_ready.front().index);
                host_video_ready.pop_front();
                stats.dropped.fetch_add(1, std::memory_order_relaxed);
            }
            // B4S (SyncOn): a picture the clock has passed, behind one that is due too, never reaches the game's
            // frames (the copy saved); its host frame goes back to the decoder.
            if (const std::optional<u64> target = SyncActive() ? SyncTarget(now) : std::nullopt) {
                while (host_video_ready.size() >= 2 && host_video_ready[1].timestamp <= *target &&
                       host_video_ready.front().timestamp + kSyncLateMs < *target) {
                    host_video_free.push_back(host_video_ready.front().index);
                    host_video_ready.pop_front();
                    stats.dropped.fetch_add(1, std::memory_order_relaxed);
                    stats.sync_dropped.fetch_add(1, std::memory_order_relaxed);
                    stats.sync_dropped_host.fetch_add(1, std::memory_order_relaxed);
                }
            }
            hf = host_video_ready.front();
            host_video_ready.pop_front();
            frame = video_free.back();
            video_free.pop_back();
        }
        const u64 t0 = NowNs();
        const size_t size = size_t(pitch) * frame_height * 3 / 2;
        std::memcpy(frame, host_video[hf.index].data(), size);
#ifndef B4S_AVPLAYER_STANDALONE // the fake GPU (b4s_headless) caches nothing
        Core::Memory::Instance()->InvalidateMemory(reinterpret_cast<VAddr>(frame), size);
#endif
        const u64 took = NowNs() - t0;
        stats.copy_ns.fetch_add(took, std::memory_order_relaxed);
        Stats::Max(stats.copy_max_ns, took);
        std::scoped_lock lock{mutex};
        host_video_free.push_back(hf.index);
        video_ready.push_back({frame, hf.timestamp});
    }
}

void Player::PromoteAudio() {
    for (;;) {
        u8* buffer;
        HostAudio chunk;
        {
            std::scoped_lock lock{mutex};
            if (host_audio.empty() || audio_free.empty()) {
                return;
            }
            chunk = std::move(host_audio.front());
            host_audio.pop_front();
            buffer = audio_free.back();
            audio_free.pop_back();
        }
        std::memcpy(buffer, chunk.pcm.data(), chunk.pcm.size());
        std::scoped_lock lock{mutex};
        audio_ready.push_back({buffer, u32(chunk.pcm.size()), chunk.timestamp});
    }
}

// MovieSound::Clock: the chunks the clock has reached (up to kAudioLeadMs ahead) to the movie audio.
// The runtime's ring plays them back to back, so a late chunk would delay all the sound after it.
void Player::PlaySound() {
    const u64 now = CurrentTime();
    while (!host_sound.empty() && host_sound.front().timestamp <= now + kAudioLeadMs) {
        const HostAudio& chunk = host_sound.front();
        if (chunk.timestamp + kSoundLateMs < now) {
            stats.sound_skipped.fetch_add(1, std::memory_order_relaxed);
        } else {
            runtime_audio_play_movie_pcm16(chunk.pcm.data(), u32(chunk.pcm.size()), 2, audio_rate);
            stats.sound_played.fetch_add(1, std::memory_order_relaxed);
        }
        host_sound.pop_front();
    }
}

// B4S: the thread that polls for pictures: its name, nice, the CPU it last ran on and its CPU time
// over the stats window (op_01: 16 polls a second with a ~235 ms gap each second, at a steady 30 fps).
void PrintPollThread(Stats& stats) {
    const s32 tid = stats.poll_tid.load(std::memory_order_relaxed);
    char path[64], line[1024];
    std::snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    FILE* f = tid ? std::fopen(path, "r") : nullptr;
    if (!f) {
        return;
    }
    const size_t n = std::fread(line, 1, sizeof line - 1, f);
    std::fclose(f);
    line[n] = 0;
    char* open = std::strchr(line, '(');
    char* close = std::strrchr(line, ')');
    if (!open || !close || close < open || !close[1] || !close[2]) {
        return;
    }
    *close = 0;
    const char state = close[2];
    long long field[40] = {}; // proc(5) numbering: 3 is the state, 14/15 utime/stime, 19 nice, 39 the CPU
    char* save = nullptr;
    int i = 3;
    for (char* tok = strtok_r(close + 2, " ", &save); tok && i < 40; tok = strtok_r(nullptr, " ", &save), ++i) {
        field[i] = std::atoll(tok);
    }
    const u64 ticks = u64(field[14] + field[15]);
    const u64 used = stats.poll_cpu_ticks ? ticks - stats.poll_cpu_ticks : 0;
    stats.poll_cpu_ticks = ticks;
    std::printf("[AvPlayer] polled by '%s' (tid %d, state %c, nice %lld, last on cpu %lld, %llu ms CPU in the window)\n",
                open + 1, tid, state, field[19], field[39],
                static_cast<unsigned long long>(used * 1000 / u64(sysconf(_SC_CLK_TCK))));
}

void Player::ReportStats(bool force) {
    if (!StatsOn()) {
        return;
    }
    const u64 now = NowNs();
    if (!stats_window_ns) {
        stats_window_ns = now;
        return;
    }
    if (!force && now - stats_window_ns < 1'000'000'000ull) {
        return;
    }
    stats_window_ns = now;
    size_t host_v, guest_v, host_a, guest_a;
    // B4S (SyncOn): which clock the pictures follow; how far the game's voice is behind the game's clock (its dry
    // spells) and how far the game's clock is behind ours (the prefill; "drift" above counts it in).
    const char* sync_clock = "nothing (the game's clock not started)";
    s64 voice_behind = 0;
    u64 clock_base = 0;
    {
        std::scoped_lock lock{mutex};
        host_v = host_video_ready.size();
        guest_v = video_ready.size();
        host_a = host_audio.size();
        guest_a = audio_ready.size();
        if (game_clock) {
            const u64 at = CurrentTime();
            AdvanceSound(at);
            clock_base = game_clock_base;
            sync_clock = audio_all.empty() ? "the game's clock"
                         : sound_taken     ? "the sound"
                                           : "nothing (no sound taken)";
            voice_behind = sound_taken ? s64(at) - s64(game_clock_base) - s64(sound_head) : 0;
        }
    }
    const u32 decoded = stats.decoded.exchange(0);
    const u64 copy_ns = stats.copy_ns.exchange(0);
    const u32 guest_min = stats.guest_ready_min.exchange(~0u);
    std::printf("[AvPlayer] stats %s t=%llu ms: video decoded %u (slowest gap %.1f ms, read max %.1f ms, "
                "copy %.2f/%.2f ms avg/max), delivered %u, dropped %u, late %u (max %llu ms), queued host %zu "
                "(max %u) game %zu (min %u), drift %lld ms; polls %u (under 8 ms apart %u, max gap %.1f ms, "
                "early %u, empty %u); audio chunks %u, delivered %u, queued host %zu "
                "game %zu, lead %lld ms, overflow %u; sound played %u, skipped %u; codec input full: "
                "video %u, audio %u; game's sound polls empty %u, early %u; video held %zu samples (%zu KB, "
                "%u this window, max %u); sync %s, following %s: dropped %u late pictures (%u before the copy), "
                "picture %lld ms from it (worst %lld), voice %lld ms behind the game's clock (ours - %llu ms)\n",
                path.c_str(), static_cast<unsigned long long>(CurrentTime()), decoded,
                stats.out_gap_max_ns.exchange(0) / 1e6, stats.read_max_ns.exchange(0) / 1e6,
                decoded ? copy_ns / 1e6 / decoded : 0.0, stats.copy_max_ns.exchange(0) / 1e6,
                stats.delivered.exchange(0), stats.dropped.exchange(0), stats.late.exchange(0),
                static_cast<unsigned long long>(stats.late_max_ms.exchange(0)), host_v,
                stats.host_max.exchange(0), guest_v, guest_min == ~0u ? 0u : guest_min,
                static_cast<long long>(stats.video_drift_ms.load()), stats.polls.exchange(0),
                stats.poll_bursts.exchange(0), stats.poll_gap_max_ns.exchange(0) / 1e6, stats.polls_early.exchange(0),
                stats.polls_empty.exchange(0), stats.audio_chunks.exchange(0),
                stats.audio_delivered.exchange(0), host_a, guest_a,
                static_cast<long long>(stats.audio_lead_ms.load()), stats.audio_overflow.exchange(0),
                stats.sound_played.exchange(0), stats.sound_skipped.exchange(0), stats.input_full_video.exchange(0),
                stats.input_full_audio.exchange(0), stats.audio_empty.exchange(0), stats.audio_early.exchange(0),
                held_video.size(), held_bytes >> 10, stats.held.exchange(0), stats.held_max.exchange(0),
                SyncActive() ? "on" : "off", sync_clock, stats.sync_dropped.exchange(0),
                stats.sync_dropped_host.exchange(0), static_cast<long long>(stats.sync_lag_ms.load()),
                static_cast<long long>(stats.sync_worst_ms.exchange(0)), static_cast<long long>(voice_behind),
                static_cast<unsigned long long>(clock_base));
    PrintPollThread(stats);
    std::fflush(stdout);
}

std::mutex g_mutex;
std::unordered_map<AvPlayerHandle, std::shared_ptr<Player>> g_players;

std::shared_ptr<Player> Find(AvPlayerHandle handle) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_players.find(handle);
    return it == g_players.end() ? nullptr : it->second;
}

s32 FormatInt(AMediaFormat* format, const char* key, s32 fallback) {
    s32 value;
    return AMediaFormat_getInt32(format, key, &value) ? value : fallback;
}

YuvLayout ReadYuvLayout(AMediaFormat* format, u32 width, u32 height) {
    YuvLayout l{};
    l.width = width;
    l.height = height;
    s32 left, top, right, bottom;
    if (AMediaFormat_getRect(format, AMEDIAFORMAT_KEY_DISPLAY_CROP, &left, &top, &right,
                             &bottom)) {
        l.crop_left = u32(left);
        l.crop_top = u32(top);
        l.width = u32(right - left + 1);
        l.height = u32(bottom - top + 1);
    }
    void* data = nullptr;
    size_t size = 0;
    if (AMediaFormat_getBuffer(format, "image-data", &data, &size) && size >= sizeof(MediaImage2)) {
        const auto* image = static_cast<const MediaImage2*>(data);
        if (image->type == 1 && image->num_planes >= 3) { // MEDIA_IMAGE_TYPE_YUV
            l.y_offset = image->plane[0].offset;
            l.y_row = image->plane[0].row_inc;
            l.u_offset = image->plane[1].offset;
            l.v_offset = image->plane[2].offset;
            l.uv_row = image->plane[1].row_inc;
            l.uv_col = image->plane[1].col_inc;
            return l;
        }
    }
    const s32 stride = FormatInt(format, AMEDIAFORMAT_KEY_STRIDE, s32(width));
    const s32 slice = FormatInt(format, "slice-height", s32(height));
    l.y_row = stride;
    l.u_offset = u32(stride * slice);
    if (FormatInt(format, AMEDIAFORMAT_KEY_COLOR_FORMAT, 0) == kColorFormatYuv420Planar) {
        l.uv_row = stride / 2;
        l.uv_col = 1;
        l.v_offset = l.u_offset + u32(stride / 2 * slice / 2);
    } else { // semi-planar (NV12)
        l.uv_row = stride;
        l.uv_col = 2;
        l.v_offset = l.u_offset + 1;
    }
    return l;
}

// One decoded picture into a guest NV12 frame (the PC player's CopyNV12Data layout).
void CopyToNv12(u8* dst, u32 pitch, u32 frame_height, const u8* src, const YuvLayout& l) {
    const u32 w = l.width, h = l.height;
    u8* const luma = dst;
    u8* const chroma = dst + pitch * frame_height;
    const u8* y_src = src + l.y_offset + l.crop_top * l.y_row + l.crop_left;
    for (u32 y = 0; y < h; ++y) {
        std::memcpy(luma + y * pitch, y_src + y * l.y_row, w);
    }
    const u32 cx = l.crop_left / 2, cy = l.crop_top / 2;
    const u8* u_src = src + l.u_offset + cy * l.uv_row + cx * l.uv_col;
    const u8* v_src = src + l.v_offset + cy * l.uv_row + cx * l.uv_col;
    const bool nv12 = l.uv_col == 2 && l.v_offset == l.u_offset + 1;
    for (u32 y = 0; y < h / 2; ++y) {
        u8* row = chroma + y * pitch;
        if (nv12) {
            std::memcpy(row, u_src + y * l.uv_row, w);
            continue;
        }
        const u8* ur = u_src + y * l.uv_row;
        const u8* vr = v_src + y * l.uv_row;
        for (u32 x = 0; x < w / 2; ++x) {
            row[2 * x] = ur[x * l.uv_col];
            row[2 * x + 1] = vr[x * l.uv_col];
        }
    }
    for (u32 y = h; y < frame_height; ++y) {
        std::memcpy(luma + y * pitch, luma + (h - 1) * pitch, w);
    }
    for (u32 y = h / 2; y < frame_height / 2; ++y) {
        std::memcpy(chroma + y * pitch, chroma + (h / 2 - 1) * pitch, w);
    }
}

// B4S, 2026-12-09 (watchdog): `name` set: that decoder (the software one), else the system's choice for the type.
AMediaCodec* OpenDecoder(AMediaExtractor* extractor, const Track& track, bool video, const char* name = nullptr) {
    AMediaFormat* format = AMediaExtractor_getTrackFormat(extractor, size_t(track.index));
    AMediaCodec* codec = name ? AMediaCodec_createCodecByName(name) : AMediaCodec_createDecoderByType(track.mime.c_str());
    if (!codec) {
        std::printf("[AvPlayer] no decoder %s%sfor %s\n", name ? name : "", name ? " " : "", track.mime.c_str());
        AMediaFormat_delete(format);
        return nullptr;
    }
    if (video) {
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_COLOR_FORMAT, kColorFormatFlexibleYuv420);
    } else {
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_PCM_ENCODING, kPcmEncoding16Bit);
    }
    media_status_t rc = AMediaCodec_configure(codec, format, nullptr, nullptr, 0);
    AMediaFormat_delete(format);
    if (rc == AMEDIA_OK) {
        rc = AMediaCodec_start(codec);
    }
    if (rc != AMEDIA_OK) {
        std::printf("[AvPlayer] cannot start the %s decoder%s%s (%d)\n", track.mime.c_str(), name ? " " : "",
                    name ? name : "", rc);
        AMediaCodec_delete(codec);
        return nullptr;
    }
    g_live_codecs.fetch_add(1, std::memory_order_relaxed);
    return codec;
}

// B4S, 2026-12-09: stopped and given back (OpenDecoder's codecs only).
void ReleaseCodec(AMediaCodec*& codec) {
    if (codec) {
        AMediaCodec_stop(codec);
        AMediaCodec_delete(codec);
        g_live_codecs.fetch_sub(1, std::memory_order_relaxed);
        codec = nullptr;
    }
}

// B4S, 2026-12-09: the codec's own name (for the log), or `fallback`.
std::string CodecName(AMediaCodec* codec, const char* fallback) {
    char* name = nullptr;
    if (codec && AMediaCodec_getName(codec, &name) == AMEDIA_OK && name) {
        std::string s{name};
        AMediaCodec_releaseName(codec, name);
        return s;
    }
    return fallback ? fallback : "";
}

// B4S, 2026-12-09 (watchdog): a software decoder for the video track's type other than `not_this`; null if none starts.
AMediaCodec* OpenSoftwareDecoder(AMediaExtractor* extractor, const Track& track, const std::string& not_this,
                                 std::string& name) {
    for (const SoftwareDecoders& s : kSoftwareVideoDecoders) {
        if (track.mime != s.mime) {
            continue;
        }
        for (const char* candidate : s.names) {
            if (!candidate || not_this == candidate) {
                continue;
            }
            if (AMediaCodec* codec = OpenDecoder(extractor, track, true, candidate)) {
                name = CodecName(codec, candidate);
                return codec;
            }
        }
    }
    return nullptr;
}

// The picture's layout until a decoder tells its own (NV12, rows of the picture's width).
YuvLayout DefaultLayout(u32 width, u32 height) {
    YuvLayout layout{};
    layout.width = width;
    layout.height = height;
    layout.y_row = s32(width);
    layout.uv_row = s32(width);
    layout.u_offset = width * height;
    layout.v_offset = layout.u_offset + 1;
    return layout;
}

// B4S, 2026-12-09 (watchdog): the video decoder that failed (`why`) gives way to the next one: after the system's choice
// the software decoder for the type, after that none (DecodeThread then plays the skip clip). One line in the log.
// True: a new decoder runs.
bool Player::NextVideoDecoder(VideoDecoder& video, const Track& track, const char* why) {
    const bool was_software = video.stage == VideoStage::Software;
    const std::string failed = !video.name.empty() ? video.name
                               : was_software      ? "(a software one for " + track.mime + ")"
                                                   : "(the system's choice for " + track.mime + ")";
    ReleaseCodec(video.codec);
    video_error = {};
    if (video.stage == VideoStage::System) {
        std::string name;
        if (AMediaCodec* codec = OpenSoftwareDecoder(extractor, track, failed, name)) {
            video = {codec, name, VideoStage::Software, 0, 0, NowNs()};
            g_watchdog_retries.fetch_add(1, std::memory_order_relaxed);
            std::printf("Runtime: AvPlayer %s: video decoder %s: %s; retrying with the software decoder %s "
                        "(B4S_MOVIE_WATCHDOG)\n",
                        path.c_str(), failed.c_str(), why, name.c_str());
            std::fflush(stdout);
            return true;
        }
    }
    video.stage = VideoStage::SkipClip;
    g_watchdog_skips.fetch_add(1, std::memory_order_relaxed);
    std::printf("Runtime: AvPlayer %s: video decoder %s%s: %s%s; the movie is played as a %llu ms black, silent clip "
                "so the game goes on (B4S_MOVIE_WATCHDOG)\n",
                path.c_str(), failed.c_str(), was_software && !video.name.empty() ? " (software)" : "", why,
                was_software ? "" : ", and no other decoder could be started",
                static_cast<unsigned long long>(kSkipMs));
    std::fflush(stdout);
    return false;
}

// B4S, 2026-12-09 (watchdog): our clock from 0 again for a movie that starts over before the game had a picture, unless
// the game's clock already runs (its first Resume ends its prefill, so it has not): sound played on our clock
// (B4S_MOVIE_SOUND=clock) and the stats stay with the pictures, which start from 0 again.
void Player::RestartClock() {
    std::scoped_lock lock{mutex};
    if (game_clock) {
        return;
    }
    start_time = Clock::now();
    paused_for = {};
    if (paused) {
        pause_start = start_time;
    }
}

void Player::DecodeThread() {
    pthread_setname_np(pthread_self(), "AvDecoder");
    runtime_thread_attach_host("AvDecoder");
    // B4S: ahead of the game's ordinary threads (B4S_AVPLAYER_NICE, default -4; 0 leaves it).
    static const int nice_value = [] {
        const char* env = std::getenv("B4S_AVPLAYER_NICE");
        return env ? std::clamp(std::atoi(env), -10, 10) : -4;
    }();
    if (nice_value) {
        setpriority(PRIO_PROCESS, 0, nice_value);
    }
    Emit(AvPlayerEvents::StatePlay);

    const Track* vtrack = VideoTrack();
    const Track* atrack = AudioTrack();
    // B4S, 2026-12-09 (watchdog): the system's video decoder for the type (B4S_MOVIE_DECODER=sw: the software one); one that
    // cannot be started gives way at once (NextVideoDecoder), and with none left the skip clip plays instead.
    VideoDecoder video;
    if (vtrack) {
        if (SoftwareVideoFirst()) {
            video.stage = VideoStage::Software;
            video.codec = OpenSoftwareDecoder(extractor, *vtrack, {}, video.name);
        } else {
            video.codec = OpenDecoder(extractor, *vtrack, true);
            video.name = CodecName(video.codec, nullptr);
        }
        video.last_ns = NowNs();
        if (!video.codec && WatchdogOn()) {
            NextVideoDecoder(video, *vtrack, "could not be started");
        }
    }
    bool to_skip_clip = video.stage == VideoStage::SkipClip; // B4S (watchdog): no decoder left
    AMediaCodec*& vcodec = video.codec;
    AMediaCodec* acodec = atrack && !to_skip_clip ? OpenDecoder(extractor, *atrack, false) : nullptr;
    if (Trace() && !to_skip_clip) {
        const std::string sound = acodec ? CodecName(acodec, "?") : atrack ? "none" : "-";
        std::printf("[AvPlayer] %s: decoders: video %s, sound %s\n", path.c_str(),
                    vcodec ? video.name.c_str() : vtrack ? "none" : "-", sound.c_str());
    }
    for (const auto& t : tracks) {
        if ((&t == vtrack && vcodec) || (&t == atrack && acodec)) {
            AMediaExtractor_selectTrack(extractor, size_t(t.index));
        }
    }

    YuvLayout layout = vcodec ? DefaultLayout(picture_width, picture_height) : YuvLayout{};
    s32 pcm_encoding = kPcmEncoding16Bit;
    u32 audio_mask = 0; // B4S: the output's channel mask (0: not given)
    bool input_eos = false, video_eos = !vcodec, audio_eos = !acodec;
    bool video_eos_queued = !vcodec, audio_eos_queued = !acodec; // end of input sent to the decoder
    s64 first_video_us = -1, first_audio_us = -1;
    u64 loop_offset_ms = 0, last_ts_ms = 0;
    std::vector<s16> pcm;
    // B4S, 2026-12-09 (watchdog): what was decoded so far, for a decoder that starts over: the last picture (its time, its
    // stream time in this pass) and the end of the sound (its time; the stream time of the last sound in this pass); what
    // comes again up to there is dropped.
    bool pictures_any = false;
    u64 last_picture_ms = 0, sound_end_ms = 0;
    s64 last_video_pts_us = -1, last_audio_pts_us = -1;
    std::optional<u64> drop_pictures_through;
    u64 drop_sound_before = 0;

    while (!stop && !to_skip_clip) {
        if (paused) {
            video.last_ns = NowNs(); // B4S (watchdog): paused time does not count
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        bool progress = false;

        // Demux: the next sample into its decoder; at the end, end of input to each decoder (as
        // soon as it has an input buffer free). B4S: held video samples go first (HoldBytes).
        if (FeedHeldVideo(vcodec)) {
            progress = true;
        }
        const bool sound_running = acodec && !audio_eos && !audio_eos_queued;
        if (input_eos) {
            for (auto [codec, queued] : {std::pair{vcodec, &video_eos_queued},
                                         std::pair{acodec, &audio_eos_queued}}) {
                if (codec && !*queued && !(codec == vcodec && !held_video.empty())) {
                    if (const ssize_t in = AMediaCodec_dequeueInputBuffer(codec, 0); CodecFailed(in)) {
                        NoteCodecError(codec == vcodec, in, "dequeueInputBuffer"); // B4S (watchdog)
                    } else if (in >= 0) {
                        AMediaCodec_queueInputBuffer(codec, size_t(in), 0, 0, 0,
                                                     AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                        *queued = true;
                        progress = true;
                    }
                }
            }
        } else {
            const s32 track = AMediaExtractor_getSampleTrackIndex(extractor);
            if (track < 0) {
                input_eos = true;
                progress = true;
            } else {
                AMediaCodec* codec = vtrack && track == vtrack->index   ? vcodec
                                     : atrack && track == atrack->index ? acodec
                                                                        : nullptr;
                if (!codec) {
                    AMediaExtractor_advance(extractor);
                    progress = true;
                } else if (codec == vcodec && !held_video.empty()) {
                    // B4S: behind the held ones (the decoder takes its samples in order), or wait.
                    if (HoldVideoSample(sound_running)) {
                        progress = true;
                    } else {
                        stats.input_full_video.fetch_add(1, std::memory_order_relaxed);
                    }
                } else if (const ssize_t in = AMediaCodec_dequeueInputBuffer(codec, 0); CodecFailed(in)) {
                    NoteCodecError(codec == vcodec, in, "dequeueInputBuffer"); // B4S (watchdog)
                } else if (in >= 0) {
                    size_t capacity = 0;
                    u8* buffer = AMediaCodec_getInputBuffer(codec, size_t(in), &capacity);
                    const u64 t0 = StatsOn() ? NowNs() : 0;
                    const ssize_t n = buffer ? AMediaExtractor_readSampleData(extractor, buffer, capacity) : -1;
                    if (t0) {
                        Stats::Max(stats.read_max_ns, NowNs() - t0); // the movie file is on /sdcard (FUSE)
                    }
                    if (const media_status_t rc =
                            AMediaCodec_queueInputBuffer(codec, size_t(in), 0, size_t(std::max<ssize_t>(n, 0)),
                                                         u64(AMediaExtractor_getSampleTime(extractor)), 0);
                        rc != AMEDIA_OK) {
                        NoteCodecError(codec == vcodec, rc, "queueInputBuffer"); // B4S (watchdog)
                    }
                    AMediaExtractor_advance(extractor);
                    progress = true;
                } else if (codec == vcodec && HoldVideoSample(sound_running)) {
                    progress = true; // B4S: the demuxer moves on to the sound behind it
                } else {
                    (codec == vcodec ? stats.input_full_video : stats.input_full_audio)
                        .fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        // Video: a decoded picture into a free host frame (B4S: then into the game's frames,
        // PromoteVideo; the decoder no longer waits for the game to hand a frame back).
        if (vcodec && !video_eos) {
            if (host_video.empty()) {
                const size_t size = size_t(pitch) * frame_height * 3 / 2;
                host_video.resize(HostVideoFrames());
                for (u32 i = 0; i < host_video.size(); ++i) {
                    host_video[i].resize(size);
                    host_video_free.push_back(i);
                }
            }
            bool have_free;
            {
                std::scoped_lock lock{mutex};
                have_free = !host_video_free.empty();
            }
            AMediaCodecBufferInfo info;
            const ssize_t out = have_free ? AMediaCodec_dequeueOutputBuffer(vcodec, &info, 0)
                                          : AMEDIACODEC_INFO_TRY_AGAIN_LATER;
            if (CodecFailed(out)) {
                NoteCodecError(true, out, "dequeueOutputBuffer"); // B4S (watchdog)
            } else if (out >= 0) {
                size_t size = 0;
                const u8* data = info.size > 0 ? AMediaCodec_getOutputBuffer(vcodec, size_t(out), &size) : nullptr;
                if (info.size > 0 && !data) {
                    NoteCodecError(true, AMEDIA_ERROR_UNKNOWN, "getOutputBuffer"); // B4S (watchdog)
                } else if (info.size > 0) {
                    if (first_video_us < 0) {
                        first_video_us = info.presentationTimeUs;
                    }
                    const u64 ts =
                        loop_offset_ms + u64(std::max<s64>(info.presentationTimeUs - first_video_us, 0)) / 1000;
                    ++video.pictures; // B4S (watchdog)
                    last_video_pts_us = info.presentationTimeUs;
                    // B4S (watchdog): a picture the replaced decoder had given already is not given twice.
                    const bool repeat = drop_pictures_through && ts <= *drop_pictures_through;
                    if (!repeat) {
                        u32 index;
                        {
                            std::scoped_lock lock{mutex};
                            index = host_video_free.back();
                            host_video_free.pop_back();
                        }
                        const u64 t0 = NowNs();
                        CopyToNv12(host_video[index].data(), pitch, frame_height, data + info.offset, layout);
                        const u64 t1 = NowNs();
                        stats.copy_ns.fetch_add(t1 - t0, std::memory_order_relaxed);
                        Stats::Max(stats.copy_max_ns, t1 - t0);
                        if (last_video_out_ns) {
                            Stats::Max(stats.out_gap_max_ns, t1 - last_video_out_ns);
                        }
                        last_video_out_ns = t1;
                        stats.decoded.fetch_add(1, std::memory_order_relaxed);
                        {
                            std::scoped_lock lock{mutex};
                            host_video_ready.push_back({index, ts});
                            const u32 depth = u32(host_video_ready.size());
                            if (depth > stats.host_max.load(std::memory_order_relaxed)) {
                                stats.host_max.store(depth, std::memory_order_relaxed);
                            }
                        }
                        last_ts_ms = std::max(last_ts_ms, ts);
                        pictures_any = true;
                        last_picture_ms = ts;
                    }
                }
                AMediaCodec_releaseOutputBuffer(vcodec, size_t(out), false);
                video_eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
                progress = true;
            } else if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                AMediaFormat* format = AMediaCodec_getOutputFormat(vcodec);
                layout = ReadYuvLayout(format, picture_width, picture_height);
                if (Trace()) {
                    std::printf("[AvPlayer] %s: video %ux%u, planes Y+%u U+%u V+%u, rows %d/%d, "
                                "chroma step %d\n",
                                path.c_str(), layout.width, layout.height, layout.y_offset,
                                layout.u_offset, layout.v_offset, layout.y_row, layout.uv_row,
                                layout.uv_col);
                }
                AMediaFormat_delete(format);
                progress = true;
            }
        }

        // Audio: decoded PCM (S16 interleaved) into the host queue (B4S: then into the game's free
        // buffers, PromoteAudio). B4S: never waits for the game to take sound (a full queue drops its
        // oldest chunk): the demuxer feeds both decoders, so a stalled sound queue froze the picture.
        if (acodec && !audio_eos) {
            AMediaCodecBufferInfo info;
            const ssize_t out = AMediaCodec_dequeueOutputBuffer(acodec, &info, 0);
            size_t size = 0;
            const u8* base = out >= 0 && !CodecFailed(out) && info.size > 0
                                 ? AMediaCodec_getOutputBuffer(acodec, size_t(out), &size)
                                 : nullptr;
            if (CodecFailed(out)) {
                NoteCodecError(false, out, "dequeueOutputBuffer"); // B4S (watchdog)
            } else if (out >= 0) {
                if (info.size > 0 && !base) {
                    NoteCodecError(false, AMEDIA_ERROR_UNKNOWN, "getOutputBuffer"); // B4S (watchdog)
                } else if (info.size > 0) {
                    const u8* data = base + info.offset;
                    last_audio_pts_us = info.presentationTimeUs; // B4S (watchdog)
                    if (first_audio_us < 0) {
                        first_audio_us = info.presentationTimeUs;
                    }
                    const u64 ts =
                        loop_offset_ms + u64(std::max<s64>(info.presentationTimeUs - first_audio_us, 0)) / 1000;
                    // To S16 stereo (mono doubled, extra channels dropped).
                    const u32 in_channels = std::max<u32>(audio_channels, 1);
                    const size_t sample_bytes = pcm_encoding == kPcmEncodingFloat ? 4 : 2;
                    const size_t frames = size_t(info.size) / (sample_bytes * in_channels);
                    pcm.resize(frames * 2);
                    // B4S, 2026-12-07: 5.1 and 7.1 mixed down instead of keeping front left and right only.
                    // The event movies (evm*_50.mp4) carry 5.1 AAC whose centre channel holds the dialogue
                    // (evm009_50: centre -25.7 dB RMS, fronts -33), and Android's AAC decoder outputs the
                    // stream's channels unless told otherwise ("audio 6 ch" in the log): the cutscenes lost their
                    // voices. The mix is the PC port's (FFmpeg swresample's default 5.1/7.1 -> stereo matrix,
                    // scaled for 16-bit output so it cannot clip): L = (FL + 0.707 C + 0.707 BL [+ 0.707 SL]) / sum,
                    // LFE left out. Channel order as Android's masks: FL FR C LFE BL|SL BR|SR [SL SR] (the masks in
                    // AudioFormat's bits, 0xFC 5.1, 0x183C 5.1 side, 0x18FC 7.1, or in audio_channel_mask_t's).
                    const bool surround =
                        (in_channels == 6 && (audio_mask == 0 || audio_mask == 0xFC || audio_mask == 0x183C ||
                                              audio_mask == 0x3F || audio_mask == 0x60F)) ||
                        (in_channels == 8 && (audio_mask == 0 || audio_mask == 0x18FC || audio_mask == 0x63F));
                    for (size_t f = 0; surround && f < frames; ++f) {
                        float s[8];
                        for (u32 c = 0; c < in_channels; ++c) {
                            const size_t at = f * in_channels + c;
                            if (sample_bytes == 4) {
                                float x;
                                std::memcpy(&x, data + at * 4, 4);
                                s[c] = std::clamp(x, -1.0f, 1.0f) * 32767.0f;
                            } else {
                                s16 v;
                                std::memcpy(&v, data + at * 2, 2);
                                s[c] = float(v);
                            }
                        }
                        constexpr float kSide = 0.70710678f;
                        const float scale = 1.0f / (1.0f + (in_channels == 8 ? 3.0f : 2.0f) * kSide);
                        float l = s[0] + kSide * (s[2] + s[4]), r = s[1] + kSide * (s[2] + s[5]);
                        if (in_channels == 8) {
                            l += kSide * s[6];
                            r += kSide * s[7];
                        }
                        pcm[f * 2] = s16(std::clamp(std::lrint(l * scale), -32768l, 32767l));
                        pcm[f * 2 + 1] = s16(std::clamp(std::lrint(r * scale), -32768l, 32767l));
                    }
                    for (size_t f = 0; !surround && f < frames; ++f) {
                        for (u32 c = 0; c < 2; ++c) {
                            const u32 from = std::min(c, in_channels - 1);
                            const size_t at = f * in_channels + from;
                            s16 v;
                            if (sample_bytes == 4) {
                                float x;
                                std::memcpy(&x, data + at * 4, 4);
                                v = s16(std::clamp(x, -1.0f, 1.0f) * 32767.0f);
                            } else {
                                std::memcpy(&v, data + at * 2, 2);
                            }
                            pcm[f * 2 + c] = v;
                        }
                    }
                    // In buffer-sized chunks.
                    size_t done = 0;
                    const size_t total = pcm.size() * sizeof(s16);
                    while (done < total) {
                        const u32 n = u32(std::min<size_t>(total - done, kAudioBufferSize));
                        const u8* from = reinterpret_cast<const u8*>(pcm.data()) + done;
                        const u64 chunk_ts = ts + (done / 4) * 1000 / audio_rate;
                        done += n;
                        // B4S (watchdog): sound decoded before the video decoder started over is not decoded twice.
                        if (chunk_ts < drop_sound_before) {
                            continue;
                        }
                        sound_end_ms = std::max(sound_end_ms, chunk_ts + u64(n / 4) * 1000 / audio_rate);
                        HostAudio chunk{std::vector<u8>(from, from + n), chunk_ts};
                        if (MovieSoundMode() == MovieSound::Clock) {
                            host_sound.push_back(chunk);
                        }
                        std::scoped_lock lock{mutex};
                        if (host_audio.size() >= kHostAudioChunks) {
                            host_audio.pop_front();
                            stats.audio_overflow.fetch_add(1, std::memory_order_relaxed);
                        }
                        host_audio.push_back(std::move(chunk));
                    }
                    stats.audio_chunks.fetch_add(1, std::memory_order_relaxed);
                    last_ts_ms = std::max(last_ts_ms, ts);
                }
                AMediaCodec_releaseOutputBuffer(acodec, size_t(out), false);
                audio_eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
                progress = true;
            } else if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                AMediaFormat* format = AMediaCodec_getOutputFormat(acodec);
                audio_channels = u32(FormatInt(format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2));
                audio_rate = u32(FormatInt(format, AMEDIAFORMAT_KEY_SAMPLE_RATE, 48000));
                pcm_encoding = FormatInt(format, AMEDIAFORMAT_KEY_PCM_ENCODING, kPcmEncoding16Bit);
                audio_mask = u32(FormatInt(format, AMEDIAFORMAT_KEY_CHANNEL_MASK, 0));
                if (Trace() || audio_rate != 48000) {
                    std::printf("[AvPlayer] %s: audio %u ch (mask %#x), %u Hz, encoding %d\n", path.c_str(),
                                audio_channels, audio_mask, audio_rate, pcm_encoding);
                }
                AMediaFormat_delete(format);
                progress = true;
            }
        }

        // B4S, 2026-12-09 (watchdog): a sound decoder that failed goes, and the movie goes on without more sound; a video
        // decoder that failed, ended its stream without a picture or gave none in WatchdogMs() of running time gives way
        // to the next (NextVideoDecoder). What the game has and what waits on the host stays; the file is read again
        // from the key frame before the last picture (from its start without one), the audio decoder starts over with
        // it, and what comes again up to the last picture and the end of the sound is dropped. No decoder left: the
        // skip clip (after the loop).
        if (audio_error.at && acodec && WatchdogOn()) {
            std::printf("Runtime: AvPlayer %s: sound decoder: an error (%lld) from %s; the movie goes on without sound "
                        "(B4S_MOVIE_WATCHDOG)\n",
                        path.c_str(), static_cast<long long>(audio_error.code), audio_error.at);
            ReleaseCodec(acodec);
            audio_eos = audio_eos_queued = true;
        }
        if (vcodec && WatchdogOn()) {
            char why[96] = {};
            if (video_error.at) {
                std::snprintf(why, sizeof why, "an error (%lld) from %s", static_cast<long long>(video_error.code),
                              video_error.at);
            } else if (!video.pictures && video_eos) {
                std::snprintf(why, sizeof why, "the end of the stream without a picture");
            } else if (!video.pictures) {
                const u64 now_ns = NowNs();
                video.run_ns += std::min<u64>(now_ns - video.last_ns, kWatchdogStepNs);
                video.last_ns = now_ns;
                if (video.run_ns >= WatchdogMs() * 1'000'000) {
                    std::snprintf(why, sizeof why, "no picture in %llu ms",
                                  static_cast<unsigned long long>(WatchdogMs()));
                }
            }
            if (why[0]) {
                if (!NextVideoDecoder(video, *vtrack, why)) {
                    to_skip_clip = true;
                    break;
                }
                s64 seek_us = first_video_us >= 0 ? std::max<s64>(last_video_pts_us, 0) : 0;
                if (acodec) {
                    seek_us = first_audio_us >= 0 ? std::min(seek_us, std::max<s64>(last_audio_pts_us, 0)) : 0;
                    AMediaCodec_flush(acodec);
                }
                AMediaExtractor_seekTo(extractor, seek_us, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
                held_video.clear();
                held_bytes = 0;
                input_eos = false;
                video_eos = video_eos_queued = false;
                audio_eos = audio_eos_queued = !acodec;
                drop_pictures_through = pictures_any ? std::optional<u64>(last_picture_ms) : std::nullopt;
                drop_sound_before = sound_end_ms;
                layout = DefaultLayout(picture_width, picture_height);
                if (!pictures_any) {
                    RestartClock();
                }
                continue;
            }
        }

        // B4S: the host queues into the game's buffers that came back; the sound that is due.
        PromoteVideo();
        PromoteAudio();
        PlaySound();
        ReportStats(false);

        if (input_eos && video_eos && audio_eos) {
            if (looping) {
                AMediaExtractor_seekTo(extractor, 0, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
                for (AMediaCodec* codec : {vcodec, acodec}) {
                    if (codec) {
                        AMediaCodec_flush(codec);
                    }
                }
                input_eos = false;
                video_eos = video_eos_queued = !vcodec;
                audio_eos = audio_eos_queued = !acodec;
                loop_offset_ms = last_ts_ms + 33;
                first_video_us = first_audio_us = -1;
                last_video_pts_us = last_audio_pts_us = -1; // B4S (watchdog): this pass's
                continue;
            }
            // Over once everything decoded was delivered. B4S: and the sound played; sound the game
            // stopped taking counts as delivered a second after the clock passed the end.
            const bool clock_past_end = CurrentTime() > last_ts_ms + 1000;
            std::unique_lock lock{mutex};
            cv.wait_for(lock, std::chrono::milliseconds(10));
            if (video_ready.empty() && host_video_ready.empty() && host_sound.empty() &&
                ((audio_ready.empty() && host_audio.empty()) || clock_past_end)) {
                break;
            }
            continue;
        }
        if (!progress) {
            std::unique_lock lock{mutex};
            cv.wait_for(lock, std::chrono::milliseconds(2));
        }
    }

    held_video.clear(); // B4S: the samples read ahead (HoldBytes) go with the decoder
    held_bytes = 0;
    ReleaseCodec(vcodec);
    ReleaseCodec(acodec);
    // B4S, 2026-12-09 (watchdog): no video decoder left. The pictures and sound already decoded go first (the host queues),
    // then the skip clip, from the last picture and the end of the sound on; the game takes it and moves on (a looping
    // movie, a menu's background, loops the clip). Our clock starts over with it if the game had no picture yet.
    if (to_skip_clip && !stop) {
        if (!pictures_any) {
            RestartClock();
        }
        last_ts_ms = std::max(last_ts_ms, PlaySkipClip(pictures_any ? last_picture_ms + 33 : 0, sound_end_ms));
    }
    ReportStats(true);
    if (!stop) {
        active = false;
        if (Trace()) {
            std::printf("[AvPlayer] %s: over (%llu ms)\n", path.c_str(),
                        static_cast<unsigned long long>(last_ts_ms));
        }
        Emit(AvPlayerEvents::StateStop);
    }
    b4s_cpu_thread_exit();
}

// B4S, 2026-12-09 (B4S_MOVIE_MISSING=skip): the file goes; the skip clip's streams take its place, as a movie of the
// game would report them (a 1920x1080 picture, stereo 48 kHz sound; the game enables or disables each as it does for
// the file's).
void Player::UseSkipClip(const char* why) {
    if (extractor) {
        AMediaExtractor_delete(extractor);
        extractor = nullptr;
    }
    if (source) {
        AMediaDataSource_delete(source);
        source = nullptr;
    }
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
    tracks.clear();
    Track video{.index = 0, .mime = "video/x-b4s-skip"};
    video.info.type = AvPlayerStreamType::Video;
    video.info.duration = kSkipMs;
    video.info.details.video.width = Common::AlignUp<u32>(kSkipWidth, 16);
    video.info.details.video.height = Common::AlignUp<u32>(kSkipHeight, 16);
    video.info.details.video.aspect_ratio = f32(kSkipWidth) / f32(kSkipHeight);
    Track audio{.index = 1, .mime = "audio/x-b4s-skip"};
    audio.info.type = AvPlayerStreamType::Audio;
    audio.info.duration = kSkipMs;
    audio.info.details.audio.channel_count = 2;
    audio.info.details.audio.sample_rate = kSkipRate;
    tracks.push_back(std::move(video));
    tracks.push_back(std::move(audio));
    picture_width = kSkipWidth;
    picture_height = kSkipHeight;
    audio_channels = 2;
    audio_rate = kSkipRate;
    duration_ms = kSkipMs;
    skip_clip = true;
    std::printf("Runtime: AvPlayer %s: %s; played as a %llu ms black, silent clip (B4S_MOVIE_MISSING=skip)\n",
                path.c_str(), why, static_cast<unsigned long long>(kSkipMs));
}

// B4S, 2026-12-09 (B4S_MOVIE_MISSING=skip): DecodeThread for the skip clip. kSkipFrames black pictures and kSkipMs of
// silence go through the host queues, the game's buffers and the events as a movie's would (it ends once the game has
// taken them, or a second after the clock passed the end for sound it no longer takes); again and again while the
// game loops it (a menu's background). Every picture is the same, so the host frames are made black once.
void Player::SkipThread() {
    pthread_setname_np(pthread_self(), "AvDecoder");
    runtime_thread_attach_host("AvDecoder");
    Emit(AvPlayerEvents::StatePlay);
    const u64 last_ts_ms = PlaySkipClip(0, 0);
    ReportStats(true);
    if (!stop) {
        active = false;
        if (Trace()) {
            std::printf("[AvPlayer] %s: skip clip over (%llu ms)\n", path.c_str(),
                        static_cast<unsigned long long>(last_ts_ms));
        }
        Emit(AvPlayerEvents::StateStop);
    }
    b4s_cpu_thread_exit();
}

// SkipThread's clip: pictures from `picture_from` ms and silence from `sound_from` ms on (B4S, 2026-12-09: both 0, or
// where the movie's decoded pictures and sound end when the watchdog has no decoder left); the last picture's time.
// After a movie's decoder the host frames are the movie's (some may still hold its pictures), made black as they go.
u64 Player::PlaySkipClip(u64 picture_from, u64 sound_from) {
    const bool video = VideoTrack() != nullptr, audio = AudioTrack() != nullptr;
    const size_t luma = size_t(pitch) * frame_height;
    const bool blacken = video && !host_video.empty();
    if (video && host_video.empty()) {
        host_video.resize(4);
        for (u32 i = 0; i < host_video.size(); ++i) {
            host_video[i].assign(luma * 3 / 2, 128); // chroma: neutral
            std::memset(host_video[i].data(), 16, luma); // luma: black (video range)
            host_video_free.push_back(i);
        }
    }
    const u64 rate = std::max<u32>(audio_rate, 1); // kSkipRate for the skip clip, the movie's after its decoder
    const u64 clip_samples = kSkipMs * rate / 1000;
    u32 frames = 0;   // pictures of this pass
    u64 samples = 0;  // silence of this pass (stereo sample frames)
    u64 offset = 0;   // the passes before (ms)
    u64 last_ts_ms = 0;
    while (!stop) {
        if (paused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        bool progress = false;
        while (video && frames < kSkipFrames) {
            u32 index;
            {
                std::scoped_lock lock{mutex};
                if (host_video_free.empty()) {
                    break;
                }
                index = host_video_free.back();
                host_video_free.pop_back();
            }
            if (blacken) {
                std::vector<u8>& frame = host_video[index];
                const size_t y = std::min(luma, frame.size());
                std::memset(frame.data(), 16, y);
                std::memset(frame.data() + y, 128, frame.size() - y);
            }
            const u64 ts = picture_from + offset + SkipFrameTime(frames++);
            {
                std::scoped_lock lock{mutex};
                host_video_ready.push_back({index, ts});
                const u32 depth = u32(host_video_ready.size());
                if (depth > stats.host_max.load(std::memory_order_relaxed)) {
                    stats.host_max.store(depth, std::memory_order_relaxed);
                }
            }
            stats.decoded.fetch_add(1, std::memory_order_relaxed);
            last_ts_ms = std::max(last_ts_ms, ts);
            progress = true;
        }
        while (audio && samples < clip_samples) {
            {
                std::scoped_lock lock{mutex};
                if (host_audio.size() >= kHostAudioChunks) {
                    break;
                }
            }
            const u64 n = std::min<u64>(clip_samples - samples, kAudioBufferSize / 4);
            HostAudio chunk{std::vector<u8>(size_t(n) * 4, 0), sound_from + offset + samples * 1000 / rate};
            if (MovieSoundMode() == MovieSound::Clock) {
                host_sound.push_back(chunk);
            }
            {
                std::scoped_lock lock{mutex};
                host_audio.push_back(std::move(chunk));
            }
            samples += n;
            stats.audio_chunks.fetch_add(1, std::memory_order_relaxed);
            progress = true;
        }
        PromoteVideo();
        PromoteAudio();
        PlaySound();
        ReportStats(false);
        if ((!video || frames == kSkipFrames) && (!audio || samples == clip_samples)) {
            if (looping) {
                offset += kSkipMs;
                frames = 0;
                samples = 0;
                continue;
            }
            const bool clock_past_end = CurrentTime() > last_ts_ms + 1000;
            std::unique_lock lock{mutex};
            cv.wait_for(lock, std::chrono::milliseconds(10));
            if (video_ready.empty() && host_video_ready.empty() && host_sound.empty() &&
                ((audio_ready.empty() && host_audio.empty()) || clock_past_end)) {
                break;
            }
            continue;
        }
        if (!progress) {
            std::unique_lock lock{mutex};
            cv.wait_for(lock, std::chrono::milliseconds(2));
        }
    }
    return last_ts_ms;
}

// ---- the API ----

AvPlayerHandle PS4_SYSV_ABI Init(AvPlayerInitData* data) {
    if (!data) {
        return nullptr;
    }
    auto player = std::make_shared<Player>();
    player->init = *data;
    player->max_video_buffers = u32(std::clamp(data->num_output_video_framebuffers, 2, 16));
    const auto handle = reinterpret_cast<AvPlayerHandle>(player.get());
    std::scoped_lock lock{g_mutex};
    g_players[handle] = std::move(player);
    return handle;
}

s32 PS4_SYSV_ABI PostInit(AvPlayerHandle handle, AvPlayerPostInitData* data) {
    return 0;
}

// B4S, 2026-12-02: a movie in the game's .pkg files, decoded on demand (MediaExtractor's custom source).
ssize_t PkgReadAt(void* node, off64_t offset, void* buffer, size_t size) {
    if (size == 0) {
        return 0;
    }
    const int64_t n = b4s_pkgfs_read(static_cast<const B4sPkgNode*>(node), buffer, size, u64(offset));
    // B4S, 2026-12-02 (0.1.2): 0 at the end, as a file's pread gives (the NDK's doc says -1, but the layers
    // that split a read into chunks take a -1 after some bytes for an error); -1 only for an error.
    return n >= 0 ? ssize_t(n) : -1;
}
ssize_t PkgSize(void* node) {
    return ssize_t(b4s_pkgfs_size(static_cast<const B4sPkgNode*>(node)));
}
void PkgClose(void*) {}

/// B4S, 2026-12-02 (0.1.2): the copies of packaged movies (CachedMovieCopy) keep under this many bytes.
constexpr u64 kMovieCacheBytes = 768ull << 20;

/// The oldest copies go until `incoming` more bytes fit under kMovieCacheBytes.
void TrimMovieCache(const std::string& dir, u64 incoming) {
    struct Entry {
        std::string path;
        u64 size;
        time_t mtime;
    };
    std::vector<Entry> all;
    u64 total = 0;
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d)) {
            if (e->d_name[0] == '.') {
                continue;
            }
            const std::string path = dir + "/" + e->d_name;
            struct stat st{};
            if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                all.push_back({path, u64(st.st_size), st.st_mtime});
                total += u64(st.st_size);
            }
        }
        closedir(d);
    }
    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.mtime < b.mtime; });
    for (const auto& e : all) {
        if (total + incoming <= kMovieCacheBytes) {
            break;
        }
        unlink(e.path.c_str());
        total -= e.size;
    }
}

/// B4S, 2026-12-02 (0.1.2): a packaged movie as a file in the app's own storage (B4S_PRIVATE_DIR/movies), for
/// MediaExtractor's fd source when the custom source falls short: a tester's phone (Xiaomi, Android 16) found
/// one track of cs-bg_00.mp4's two through it, and the character select waited for its video for ever (the
/// bytes were right: tools/app/pkgtest/pkgfs_verify.c). Kept (up to kMovieCacheBytes) for the next time.
std::string CachedMovieCopy(const B4sPkgNode* node, const char* guest) {
    const char* root = std::getenv("B4S_PRIVATE_DIR");
    if (!root || !*root) {
        return {};
    }
    const std::string dir = std::string(root) + "/movies";
    mkdir(dir.c_str(), 0700);
    const char* base = std::strrchr(guest, '/');
    const std::string path = dir + "/" + (base ? base + 1 : guest);
    const u64 size = b4s_pkgfs_size(node);
    struct stat st{};
    if (stat(path.c_str(), &st) == 0 && u64(st.st_size) == size) {
        return path;
    }
    TrimMovieCache(dir, size);
    const std::string tmp = path + ".tmp";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return {};
    }
    std::vector<u8> buffer(1 << 20);
    bool ok = true;
    for (u64 at = 0; ok && at < size;) {
        const int64_t n = b4s_pkgfs_read(node, buffer.data(), buffer.size(), at);
        ok = n > 0;
        for (int64_t done = 0; ok && done < n;) {
            const ssize_t w = write(fd, buffer.data() + done, size_t(n - done));
            ok = w > 0;
            done += w > 0 ? w : 0;
        }
        at += ok ? u64(n) : 0;
    }
    ok = close(fd) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return {};
    }
    return path;
}

// The movie's file (or package entry) into the player's extractor. B4S, 2026-12-09: null, or why it cannot be played
// (AddSource: the skip clip, or a failure with B4S_MOVIE_MISSING=off).
const char* OpenSource(Player& p, const char* filename, const char* host) {
    struct stat st{};
    // B4S: from the packages, unless the file is on the host (BB_MODS_DIR's re-encoded movies, a game folder).
    const B4sPkgNode* packaged = b4s_pkgfs_lookup_guest(filename);
    if (packaged && !b4s_pkgfs_is_dir(packaged) && (stat(host, &st) != 0 || !S_ISREG(st.st_mode))) {
        if (b4s_pkgfs_size(packaged) == 0) {
            return "an empty file"; // B4S, 2026-12-09
        }
        p.source = AMediaDataSource_new();
        if (!p.source) {
            return "not readable (no data source)";
        }
        AMediaDataSource_setUserdata(p.source, const_cast<B4sPkgNode*>(packaged));
        AMediaDataSource_setReadAt(p.source, PkgReadAt);
        AMediaDataSource_setGetSize(p.source, PkgSize);
        AMediaDataSource_setClose(p.source, PkgClose);
        p.extractor = AMediaExtractor_new();
        const bool custom = AMediaExtractor_setDataSourceCustom(p.extractor, p.source) == AMEDIA_OK;
        const size_t found = custom ? AMediaExtractor_getTrackCount(p.extractor) : 0;
        if (found < 2) {
            // B4S (0.1.2): a movie has its picture and its sound; fewer tracks through the custom source
            // (or none): a copy in the app's files, read as a file.
            const std::string copy = CachedMovieCopy(packaged, filename);
            const int fd = copy.empty() ? -1 : open(copy.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd >= 0 && fstat(fd, &st) == 0) {
                AMediaExtractor_delete(p.extractor);
                AMediaDataSource_delete(p.source);
                p.source = nullptr;
                p.fd = fd;
                p.extractor = AMediaExtractor_new();
                if (AMediaExtractor_setDataSourceFd(p.extractor, p.fd, 0, st.st_size) != AMEDIA_OK) {
                    std::printf("[AvPlayer] %s: not a playable movie (copy %s)\n", filename, copy.c_str());
                    return "not a playable movie";
                }
                std::printf("[AvPlayer] %s: %zu track(s) through the package source; played from a copy (%s), "
                            "%zu tracks\n",
                            filename, found, copy.c_str(), AMediaExtractor_getTrackCount(p.extractor));
            } else {
                if (fd >= 0) {
                    close(fd);
                }
                if (!custom) {
                    std::printf("[AvPlayer] %s: not a playable movie (read from the package)\n", filename);
                    return "not a playable movie";
                }
                std::printf("[AvPlayer] %s: %zu track(s) through the package source, no copy possible\n", filename,
                            found);
            }
        }
    } else {
        p.fd = open(host, O_RDONLY | O_CLOEXEC);
        if (p.fd < 0 || fstat(p.fd, &st) != 0) {
            const bool missing = p.fd < 0 && errno == ENOENT;
            std::printf("[AvPlayer] cannot open %s (%s)\n", filename, host);
            return missing ? "missing" : "cannot be opened";
        }
        if (st.st_size == 0) {
            return "an empty file"; // B4S, 2026-12-09
        }
        p.extractor = AMediaExtractor_new();
        if (AMediaExtractor_setDataSourceFd(p.extractor, p.fd, 0, st.st_size) != AMEDIA_OK) {
            std::printf("[AvPlayer] %s: not a playable movie\n", filename);
            return "not a playable movie";
        }
    }
    return nullptr;
}

s32 PS4_SYSV_ABI AddSource(AvPlayerHandle handle, const char* filename) {
    const auto p = Find(handle);
    if (!p || !filename) {
        return -1;
    }
    char host[1024];
    if (runtime_file_translate(filename, host, sizeof host) != 0) {
        std::printf("[AvPlayer] cannot translate %s\n", filename);
        return -1;
    }
    p->path = filename;
    // B4S, 2026-12-09 (B4S_MOVIE_MISSING): why the file is played as the skip clip (null: it is played).
    const char* skip = OpenSource(*p, filename, host);
    if (skip && !runtime_file_movie_skip()) {
        return -1;
    }
    const size_t count = skip ? 0 : AMediaExtractor_getTrackCount(p->extractor);
    for (size_t i = 0; i < count; ++i) {
        AMediaFormat* format = AMediaExtractor_getTrackFormat(p->extractor, i);
        const char* mime = nullptr;
        AMediaFormat_getString(format, AMEDIAFORMAT_KEY_MIME, &mime);
        Track track{.index = s32(i), .mime = mime ? mime : ""};
        s64 duration_us = 0;
        AMediaFormat_getInt64(format, AMEDIAFORMAT_KEY_DURATION, &duration_us);
        track.info.duration = u64(std::max<s64>(duration_us, 0)) / 1000;
        const char* language = nullptr;
        AMediaFormat_getString(format, AMEDIAFORMAT_KEY_LANGUAGE, &language);
        if (track.mime.starts_with("video/")) {
            const u32 w = u32(FormatInt(format, AMEDIAFORMAT_KEY_WIDTH, 0));
            const u32 h = u32(FormatInt(format, AMEDIAFORMAT_KEY_HEIGHT, 0));
            track.info.type = AvPlayerStreamType::Video;
            track.info.details.video.width = Common::AlignUp<u32>(w, 16);
            track.info.details.video.height = Common::AlignUp<u32>(h, 16);
            track.info.details.video.aspect_ratio = h ? f32(w) / f32(h) : 1.0f;
            if (language) {
                std::memcpy(track.info.details.video.language_code, language,
                            std::min<size_t>(std::strlen(language), 3));
            }
            p->picture_width = w;
            p->picture_height = h;
        } else if (track.mime.starts_with("audio/")) {
            track.info.type = AvPlayerStreamType::Audio;
            // B4S, 2026-12-08: the stream says 2 channels, what GetAudioData hands out (S16 stereo, 5.1 and 7.1 mixed
            // down, mono doubled), not the file's count. uMovie (v1.02) sets its movie voice up with the count from
            // here (0xb3d630: channel_count to movie+0x1d4, then 0xdf9830 -> the voice's vtable +0x130) and feeds it
            // the bytes of each GetAudioData chunk without reading the chunk's own count (0xb3dac1 -> 0xdf9b20 takes
            // p_data and size only). The 5.1 movies (evp*: a character's intro at a stage start, evm*/evs*: the
            // story cutscenes) got a 6-channel voice reading stereo: three stereo frames per voice frame, the sound
            // at 3x speed and each 49,152-byte block (256 ms) played out in 85 ms, then silence until the next one
            // (the testers' squeaky, choppy voices; docs/research/audio-chop-2026-12-08.md). The stereo movies (op,
            // cs-bg, end) always had 2. B4S_AVPLAYER_STREAM_CHANNELS=source reports the file's count, as before.
            const u32 file_channels = u32(FormatInt(format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2));
            static const bool report_source = [] {
                const char* env = std::getenv("B4S_AVPLAYER_STREAM_CHANNELS");
                return env && !std::strcmp(env, "source");
            }();
            track.info.details.audio.channel_count = u16(report_source ? file_channels : 2u);
            if (file_channels != 2) {
                std::printf("[AvPlayer] %s: audio %u ch in the file, the stream reports %u (S16 stereo out)\n", filename,
                            file_channels, u32(track.info.details.audio.channel_count));
            }
            track.info.details.audio.sample_rate = u32(FormatInt(format, AMEDIAFORMAT_KEY_SAMPLE_RATE, 48000));
            track.info.details.audio.size = 0;
            if (language) {
                std::memcpy(track.info.details.audio.language_code, language,
                            std::min<size_t>(std::strlen(language), 3));
            }
        } else {
            AMediaFormat_delete(format);
            continue;
        }
        p->duration_ms = std::max(p->duration_ms, track.info.duration);
        p->tracks.push_back(std::move(track));
        AMediaFormat_delete(format);
    }
    // B4S, 2026-12-09: a stub that plays (one picture, a fraction of a second, even with longer sound) would still hang
    // the game (see kSkipFrames): judged by its picture's length.
    if (!skip && runtime_file_movie_skip()) {
        bool picture = false;
        u64 picture_ms = 0;
        for (const Track& t : p->tracks) {
            if (t.info.type == AvPlayerStreamType::Video) {
                picture = true;
                picture_ms = std::max(picture_ms, t.info.duration);
            }
        }
        if (!picture) {
            skip = "no picture";
        } else if (picture_ms < kSkipMinMovieMs) {
            skip = picture_ms ? "picture shorter than 1 s" : "picture without a length";
        }
    }
    if (skip) {
        p->UseSkipClip(skip);
    } else {
        std::printf("Runtime: AvPlayer %s: %zu streams, %llu ms (MediaCodec)\n", filename,
                    p->tracks.size(), static_cast<unsigned long long>(p->duration_ms));
    }
    p->active = true;
    p->OnHostThread("AvPlayerEvents", [](Player& self) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        self.Emit(AvPlayerEvents::StateReady);
    });
    return 0;
}

s32 PS4_SYSV_ABI StreamCount(AvPlayerHandle handle) {
    const auto p = Find(handle);
    return p ? s32(p->tracks.size()) : -1;
}

s32 PS4_SYSV_ABI GetStreamInfo(AvPlayerHandle handle, u32 stream_id, AvPlayerStreamInfo* info) {
    const auto p = Find(handle);
    if (!p || !info || stream_id >= p->tracks.size()) {
        return -1;
    }
    *info = p->tracks[stream_id].info;
    return 0;
}

s32 PS4_SYSV_ABI EnableStream(AvPlayerHandle handle, u32 stream_id) {
    const auto p = Find(handle);
    if (!p || stream_id >= p->tracks.size()) {
        return -1;
    }
    p->tracks[stream_id].enabled = true;
    return 0;
}

s32 PS4_SYSV_ABI DisableStream(AvPlayerHandle handle, u32 stream_id) {
    const auto p = Find(handle);
    if (!p || stream_id >= p->tracks.size()) {
        return -1;
    }
    p->tracks[stream_id].enabled = false;
    return 0;
}

// Called on a guest thread: the game's allocators run here, through FEX.
s32 PS4_SYSV_ABI Start(AvPlayerHandle handle) {
    const auto p = Find(handle);
    if (!p || (!p->extractor && !p->skip_clip) || p->started.exchange(true)) {
        return p ? 0 : -1;
    }
    const auto& mem = p->init.memory_replacement;
    if (p->VideoTrack()) {
        p->frame_width = Common::AlignUp<u32>(p->picture_width, 16);
        p->frame_height = Common::AlignUp<u32>(p->picture_height, 16);
        p->pitch = Common::AlignUp<u32>(p->picture_width, 64);
        const u32 size = p->pitch * p->frame_height * 3 / 2;
        for (u32 i = 0; i < p->max_video_buffers; ++i) {
            auto* buffer = reinterpret_cast<u8*>(GuestCall(
                reinterpret_cast<const void*>(mem.allocate_texture), mem.object_ptr, 0x100u, size));
            if (!buffer) {
                break;
            }
            p->video_all.push_back(buffer);
        }
        p->video_free = p->video_all;
    }
    if (p->AudioTrack()) {
        for (u32 i = 0; i < p->max_video_buffers * 2; ++i) {
            auto* buffer = reinterpret_cast<u8*>(GuestCall(
                reinterpret_cast<const void*>(mem.allocate), mem.object_ptr, 0x10u, kAudioBufferSize));
            if (!buffer) {
                break;
            }
            p->audio_all.push_back(buffer);
        }
        p->audio_free = p->audio_all;
    }
    if (Trace()) {
        std::printf("[AvPlayer] %s: start, %zu video and %zu audio buffers\n", p->path.c_str(),
                    p->video_all.size(), p->audio_all.size());
    }
    p->start_time = Clock::now();
    p->paused_for = {};
    p->decoder = std::thread([p] {
        if (p->skip_clip) {
            p->SkipThread(); // B4S: B4S_MOVIE_MISSING=skip
        } else {
            p->DecodeThread();
        }
    });
    return 0;
}

void StopDecoder(Player& p) {
    p.stop = true;
    p.cv.notify_all();
    if (p.decoder.joinable()) {
        p.decoder.join();
    }
}

s32 PS4_SYSV_ABI Stop(AvPlayerHandle handle) {
    const auto p = Find(handle);
    if (!p) {
        return -1;
    }
    StopDecoder(*p);
    if (p->active.exchange(false)) {
        p->OnHostThread("AvPlayerEvents", [](Player& self) { self.Emit(AvPlayerEvents::StateStop); });
    }
    runtime_audio_stop_movie();
    return 0;
}

s32 PS4_SYSV_ABI Pause(AvPlayerHandle handle) {
    const auto p = Find(handle);
    if (p && !p->paused.exchange(true)) {
        p->pause_start = Clock::now();
    }
    return 0;
}

s32 PS4_SYSV_ABI Resume(AvPlayerHandle handle) {
    const auto p = Find(handle);
    if (p && p->paused.exchange(false)) {
        p->paused_for += Clock::now() - p->pause_start;
        p->cv.notify_all();
    }
    // B4S (SyncOn): uMovie's first Resume ends its prefill; its clock starts from 0 right after it (0xb3c660) and
    // stops with ours when it pauses (0xb3c720, 0xb3ac00), so it stays ours minus the time until here.
    if (p) {
        std::scoped_lock lock{p->mutex};
        if (!p->game_clock) {
            p->game_clock = true;
            p->game_clock_base = p->sound_at = p->CurrentTime();
        }
    }
    return 0;
}

s32 PS4_SYSV_ABI SetLooping(AvPlayerHandle handle, bool looping) {
    if (const auto p = Find(handle)) {
        p->looping = looping;
    }
    return 0;
}

s32 PS4_SYSV_ABI SetAvSyncMode(AvPlayerHandle handle, AvPlayerAvSyncMode mode) {
    if (const auto p = Find(handle)) {
        p->sync_mode = mode;
    }
    return 0;
}

bool PS4_SYSV_ABI IsActive(AvPlayerHandle handle) {
    const auto p = Find(handle);
    return p && p->active;
}

u64 PS4_SYSV_ABI CurrentTime(AvPlayerHandle handle) {
    const auto p = Find(handle);
    return p ? p->CurrentTime() : 0;
}

// The next frame whose time has come; the one delivered before goes back to the decoder.
bool NextVideoFrame(Player& p, VideoFrame& out) {
    if (!p.active || p.paused) {
        return false;
    }
    const u64 now = p.CurrentTime();
    if (StatsOn()) { // the game's polls: how often, and how close together
        const u64 t = NowNs();
        p.stats.polls.fetch_add(1, std::memory_order_relaxed);
        p.stats.poll_tid.store(s32(gettid()), std::memory_order_relaxed);
        if (const u64 last = p.stats.last_poll_ns.exchange(t, std::memory_order_relaxed)) {
            Stats::Max(p.stats.poll_gap_max_ns, t - last);
            if (t - last < 8'000'000) {
                p.stats.poll_bursts.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    std::scoped_lock lock{p.mutex};
    const u32 depth = u32(p.video_ready.size());
    if (depth < p.stats.guest_ready_min.load(std::memory_order_relaxed)) {
        p.stats.guest_ready_min.store(depth, std::memory_order_relaxed);
    }
    if (p.video_ready.empty()) {
        p.stats.polls_empty.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const bool on_clock = VideoOnClock() && p.sync_mode == AvPlayerAvSyncMode::Default;
    if (on_clock && p.video_ready.front().timestamp > now + kVideoEarlyMs) {
        p.stats.polls_early.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    // B4S (B4S_AVPLAYER_VIDEO=clock): frames behind a newer frame that is more than a frame late are
    // skipped, so a late stretch catches up with the clock (kVideoEarlyMs, kSkipLateMs).
    while (on_clock && p.video_ready.size() >= 2 && p.video_ready[1].timestamp + kSkipLateMs <= now) {
        p.video_free.push_back(p.video_ready.front().data);
        p.video_ready.pop_front();
        p.stats.dropped.fetch_add(1, std::memory_order_relaxed);
    }
    // B4S (SyncOn): the newest picture not later than the clock (one up to kSyncLateMs late is kept); the ones
    // before it go back to the decoder unseen. The game copies the picture it gets (0xb3d830), so the frame rules
    // are as before: the one handed stays the game's until its next call. The clock is followed for the stats with
    // B4S_AVPLAYER_SYNC=0 too (nothing dropped).
    const std::optional<u64> target = p.SyncTarget(now);
    const bool catch_up = target && p.SyncActive();
    while (catch_up && p.video_ready.size() >= 2 && p.video_ready[1].timestamp <= *target &&
           p.video_ready.front().timestamp + kSyncLateMs < *target) {
        p.video_free.push_back(p.video_ready.front().data);
        p.video_ready.pop_front();
        p.stats.dropped.fetch_add(1, std::memory_order_relaxed);
        p.stats.sync_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    if (p.video_current) {
        p.video_free.push_back(*p.video_current);
    }
    out = p.video_ready.front();
    p.video_ready.pop_front();
    p.video_current = out.data;
    p.stats.delivered.fetch_add(1, std::memory_order_relaxed);
    if (target) { // > 0: the picture is ahead of the clock (uMovie's ring holds it until its time)
        const s64 lag = s64(out.timestamp) - s64(*target);
        p.stats.sync_lag_ms.store(lag, std::memory_order_relaxed);
        if (lag < p.stats.sync_worst_ms.load(std::memory_order_relaxed)) {
            p.stats.sync_worst_ms.store(lag, std::memory_order_relaxed);
        }
    }
    const s64 drift = s64(out.timestamp) - s64(now); // < 0: the picture is behind the clock
    p.stats.video_drift_ms.store(drift, std::memory_order_relaxed);
    if (drift < -50) { // more than about one and a half frames late
        p.stats.late.fetch_add(1, std::memory_order_relaxed);
        Stats::Max(p.stats.late_max_ms, u64(-drift));
    }
    p.cv.notify_all();
    return true;
}

bool PS4_SYSV_ABI GetVideoDataEx(AvPlayerHandle handle, AvPlayerFrameInfoEx* info) {
    const auto p = Find(handle);
    VideoFrame frame;
    if (!p || !info || !NextVideoFrame(*p, frame)) {
        return false;
    }
    *info = {};
    info->p_data = frame.data;
    info->timestamp = frame.timestamp;
    auto& v = info->details.video;
    v.width = p->frame_width;
    v.height = p->frame_height;
    v.aspect_ratio = 1.0f; // the PC player reports the sample aspect ratio (square pixels)
    v.crop_right_offset = p->pitch - p->picture_width;
    v.crop_bottom_offset = p->frame_height - p->picture_height;
    v.pitch = p->pitch;
    v.luma_bit_depth = 8;
    v.chroma_bit_depth = 8;
    return true;
}

bool PS4_SYSV_ABI GetVideoData(AvPlayerHandle handle, AvPlayerFrameInfo* info) {
    const auto p = Find(handle);
    VideoFrame frame;
    if (!p || !info || !NextVideoFrame(*p, frame)) {
        return false;
    }
    *info = {};
    info->p_data = frame.data;
    info->timestamp = frame.timestamp;
    info->details.video.width = p->frame_width;
    info->details.video.height = p->frame_height;
    info->details.video.aspect_ratio = 1.0f;
    return true;
}

bool PS4_SYSV_ABI GetAudioData(AvPlayerHandle handle, AvPlayerFrameInfo* info) {
    const auto p = Find(handle);
    if (!p || !info || !p->active || p->paused) {
        return false;
    }
    const u64 now = p->CurrentTime();
    AudioChunk chunk;
    {
        std::scoped_lock lock{p->mutex};
        p->AdvanceSound(now); // B4S (SyncOn): the voice up to now, on the sound it had
        if (p->audio_ready.empty() || p->audio_ready.front().timestamp > now + kAudioLeadMs) {
            // B4S: nothing decoded for the game's movie voice (it runs dry) / only sound for later.
            (p->audio_ready.empty() ? p->stats.audio_empty : p->stats.audio_early)
                .fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (p->audio_current) {
            p->audio_free.push_back(*p->audio_current);
        }
        chunk = p->audio_ready.front();
        p->audio_ready.pop_front();
        p->audio_current = chunk.data;
        // B4S (SyncOn): the game's voice has sound up to this chunk's end (S16 stereo, rounded up to a ms). After a gap
        // in the sound taken (a loop, chunks dropped from a full host queue) the voice plays on with this chunk.
        if (!p->sound_taken) {
            p->sound_taken = true;
            p->sound_head = chunk.timestamp;
        } else if (chunk.timestamp > p->sound_end) {
            p->sound_head += chunk.timestamp - p->sound_end;
        }
        const u64 rate = std::max<u32>(p->audio_rate, 1);
        p->sound_end = std::max(p->sound_end, chunk.timestamp + (u64(chunk.size / 4) * 1000 + rate - 1) / rate);
        p->stats.audio_delivered.fetch_add(1, std::memory_order_relaxed);
        p->stats.audio_lead_ms.store(s64(chunk.timestamp) - s64(now), std::memory_order_relaxed);
        p->cv.notify_all();
    }
    *info = {};
    info->p_data = chunk.data;
    info->timestamp = chunk.timestamp;
    info->details.audio.channel_count = 2;
    info->details.audio.sample_rate = p->audio_rate;
    info->details.audio.size = chunk.size;
    if (MovieSoundMode() == MovieSound::Pull) {
        runtime_audio_play_movie_pcm16(chunk.data, chunk.size, 2, p->audio_rate);
    }
    return true;
}

// Called on a guest thread: the game's deallocators run here, through FEX.
s32 PS4_SYSV_ABI Close(AvPlayerHandle handle) {
    std::shared_ptr<Player> p;
    {
        std::scoped_lock lock{g_mutex};
        const auto it = g_players.find(handle);
        if (it == g_players.end()) {
            return 0;
        }
        p = it->second;
        g_players.erase(it);
    }
    p->closed = true;
    p->active = false;
    StopDecoder(*p);
    const auto& mem = p->init.memory_replacement;
    for (u8* buffer : p->video_all) {
        GuestCall(reinterpret_cast<const void*>(mem.deallocate_texture), mem.object_ptr, buffer);
    }
    for (u8* buffer : p->audio_all) {
        GuestCall(reinterpret_cast<const void*>(mem.deallocate), mem.object_ptr, buffer);
    }
    runtime_audio_stop_movie();
    if (Trace()) {
        std::printf("[AvPlayer] %s: closed\n", p->path.c_str());
    }
    return 0;
}

s32 PS4_SYSV_ABI JumpToTime(AvPlayerHandle handle, u64 time_ms) {
    std::printf("[AvPlayer] JumpToTime(%llu) not supported\n", static_cast<unsigned long long>(time_ms));
    return 0;
}

u64 PS4_SYSV_ABI Unsupported() {
    return 0;
}

} // namespace

namespace {

struct Export {
    const char* nid;
    const void* fn;
};

// NID -> function, for the fake GPU (b4s_headless) and for RegisterLib.
const Export kExports[] = {
    {"aS66RI0gGgo", reinterpret_cast<const void*>(Init)},
    {"HD1YKVU26-M", reinterpret_cast<const void*>(PostInit)},
    {"KMcEa+rHsIo", reinterpret_cast<const void*>(AddSource)},
    {"hdTyRzCXQeQ", reinterpret_cast<const void*>(StreamCount)},
    {"d8FcbzfAdQw", reinterpret_cast<const void*>(GetStreamInfo)},
    {"ODJK2sn9w4A", reinterpret_cast<const void*>(EnableStream)},
    {"BOVKAzRmuTQ", reinterpret_cast<const void*>(DisableStream)},
    {"ET4Gr-Uu07s", reinterpret_cast<const void*>(Start)},
    {"ZC17w3vB5Lo", reinterpret_cast<const void*>(Stop)},
    {"9y5v+fGN4Wk", reinterpret_cast<const void*>(Pause)},
    {"w5moABNwnRY", reinterpret_cast<const void*>(Resume)},
    {"OVths0xGfho", reinterpret_cast<const void*>(SetLooping)},
    {"k-q+xOxdc3E", reinterpret_cast<const void*>(SetAvSyncMode)},
    {"UbQoYawOsfY", reinterpret_cast<const void*>(IsActive)},
    {"wwM99gjFf1Y", reinterpret_cast<const void*>(CurrentTime)},
    {"JdksQu8pNdQ", reinterpret_cast<const void*>(GetVideoDataEx)},
    {"o3+RWnHViSg", reinterpret_cast<const void*>(GetVideoData)},
    {"Wnp1OVcrZgk", reinterpret_cast<const void*>(GetAudioData)},
    {"NkJwDzKmIlw", reinterpret_cast<const void*>(Close)},
    {"XC9wM+xULz8", reinterpret_cast<const void*>(JumpToTime)},
    // Not used by this game: AddSourceEx, InitEx, ChangeStream, SetTrickSpeed, logging.
    {"x8uvuFOPZhU", reinterpret_cast<const void*>(Unsupported)},
    {"o9eWRkSL+M4", reinterpret_cast<const void*>(Unsupported)},
    {"buMCiJftcfw", reinterpret_cast<const void*>(Unsupported)},
    {"av8Z++94rs0", reinterpret_cast<const void*>(Unsupported)},
    {"eBTreZ84JFY", reinterpret_cast<const void*>(Unsupported)},
    {"yN7Jhuv8g24", reinterpret_cast<const void*>(Unsupported)},
};

} // namespace

#ifndef B4S_AVPLAYER_STANDALONE
void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    for (const auto& e : kExports) {
        LIB_FUNCTION(e.nid, "libSceAvPlayer", 1, "libSceAvPlayer", e.fn);
    }
}
#endif

} // namespace Libraries::AvPlayer

extern "C" uintptr_t b4s_avplayer_resolve(const char* nid) {
    for (const auto& e : Libraries::AvPlayer::kExports) {
        if (std::strcmp(e.nid, nid) == 0) {
            return reinterpret_cast<uintptr_t>(e.fn);
        }
    }
    return 0;
}

// B4S, 2026-12-09: the game ends (SDL's quit, gpu/shim/bbgpu.cpp; Recents and the activity's end through
// GameActivity.nativeReleaseMedia, b4s/app_android.c): every movie's decoder thread stops and gives its decoders back
// before the process goes, waiting up to `wait_ms` for them. The system frees a dead process's decoders too, but in its
// own time, and a phone's hardware decoder has a limited number of sessions while the next start can come at once.
extern "C" void b4s_avplayer_shutdown(int wait_ms) {
    using namespace Libraries::AvPlayer;
    std::vector<std::shared_ptr<Player>> players;
    {
        std::scoped_lock lock{g_mutex};
        for (const auto& entry : g_players) {
            players.push_back(entry.second);
        }
    }
    for (const auto& p : players) {
        p->stop = true;
        p->cv.notify_all();
    }
    const auto until = Clock::now() + std::chrono::milliseconds(std::max(wait_ms, 0));
    while (g_live_codecs.load() > 0 && Clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!players.empty()) {
        std::printf("Runtime: AvPlayer: %zu movie(s) stopped as the game ends, %d decoder(s) still open\n",
                    players.size(), g_live_codecs.load());
        std::fflush(stdout);
    }
}
