// B4S-Android (GPL-2.0-or-later): a Linux PC test of the missing-movie path (B4S_MOVIE_MISSING, 2026-12-09):
// runtime/gpu/compat/avplayer_android.cpp (the AvPlayer, built standalone over a fake NDK media layer, fakendk/) and
// runtime/pcport/runtime_file.c (movie_file_host.c), driven by a model of the game's movie code as read in the eboot
// (v1.02): uMovie's states (0xb3ac00: 1 open 0xb3add0, 2 wait for StateReady 0xb3d4e0, 3 prefill 0xb3d6b0, 4 ready,
// 5 play 0xb3b160, 8/9 close 0xb3ab00, 10 idle), its 20-slot ring and draw (0xb3c800), its sound thread (0xb3da40:
// sound up to 165 ms past the last picture), and the movie manager's (0x9874e0: 0 resource request 0x986f90, 1 wait
// for the rMovieOnDisk resource, 2 make uMovie 0x9873a0, 3 -> 5, 5 wait for uMovie ready/playing 0x9879a0, 6 wait
// for its end 0x987b10, 7 done). B4S, 2026-12-09: the resource also fails when the opened file has 0 bytes (the
// resource loader thread 0xdc7ea0 takes its size at 0xdc830d and gives up at 0xdc8316), as the phone showed at a
// removed stage intro (docs/research/lite-white-screen-2026-12-09.md). The model is our reading of the code, not the
// game; the phone has the last word.
//
//   tools/app/movietest/run.sh   (builds this, runs it with B4S_MOVIE_MISSING unset and =off, and with
//                                 B4S_MOVIE_WATCHDOG=off)
//
// Checks, by B4S_MOVIE_MISSING (unset = skip):
//   skip: a missing, empty, unreadable, picture-less or < 1 s movie opens as the 600 ms skip clip (2 streams, 1920x1088
//         frames) and the model's manager reaches "done" in ~1-2 s, sound on or off; a looping skip clip (a menu's
//         background) keeps delivering pictures until closed; a normal movie is untouched (its own streams).
//         B4S, 2026-12-09 (the video watchdog, B4S_MOVIE_WATCHDOG on, its 2.5 s limit): movies decoded by fake decoders
//         (fake_ndk_media.h, below). A working one and one whose first picture comes after 1.5 s play on it; one that
//         never gives a picture, fails at its first output (AMEDIACODEC_ERROR_RECLAIMED), cannot be configured or is
//         missing gives way to the software decoder, which plays the whole movie from its first picture with sound and
//         pictures in order; one that fails after 40 pictures goes on with the software decoder from there, nothing
//         given twice; with the software decoder stuck too (or missing) the skip clip plays (18 black pictures) and the
//         game moves on, a looping one loops it; b4s_avplayer_shutdown gives every decoder back. No decoder is left open
//         after any movie.
//   off:  AddSource fails as before, and the model shows the hangs: a missing or empty file stops the manager in
//         state 1 (the resource), a playable movie too short to fill the prefill in state 5 (uMovie never ready).
//   B4S_MOVIE_WATCHDOG=off: a stuck or failing decoder hangs the model in state 5 as before (no crash on the error code).
// No game data: the "movies" are small text files the fake extractor understands ("FAKEMP4 <kind> <ms> ...").
#define B4S_AVPLAYER_STANDALONE 1
#include "../../../runtime/gpu/compat/avplayer_android.cpp"

#include <sys/stat.h>

#include <cstdarg>
#include <fstream>
#include <map>

using namespace Libraries::AvPlayer;

// ---- the runtime's and FEX's functions the player calls ----
extern "C" {
int movie_file_test(const char* app0, const char* user);
int64_t runtime_file_open(const char* path, int flags, int mode);
int64_t runtime_file_close(int fd);
int64_t runtime_file_fstat(int fd, void* guest_stat);
uint64_t b4s_guest_call(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    using F = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    return reinterpret_cast<F>(fn)(a0, a1, a2, a3, a4, a5);
}
void b4s_cpu_thread_exit(void) {}
void runtime_thread_attach_host(const char*) {}
std::atomic<u64> g_movie_pcm{0};
void runtime_audio_play_movie_pcm16(const void*, uint32_t size_bytes, uint32_t, uint32_t) {
    g_movie_pcm += size_bytes;
}
void runtime_audio_stop_movie(void) {}
const B4sPkgNode* b4s_pkgfs_lookup_guest(const char*) {
    return nullptr;
}
int b4s_pkgfs_is_dir(const B4sPkgNode*) {
    return 0;
}
uint64_t b4s_pkgfs_size(const B4sPkgNode*) {
    return 0;
}
int64_t b4s_pkgfs_read(const B4sPkgNode*, void*, uint64_t, uint64_t) {
    return -1;
}
}

// ---- a fake NDK media layer ----
// A movie is a text file: "FAKEMP4 <kind> <ms> [<sound ms>] [hw=<mode>] [sw=<mode>]", kind "av" (picture and sound) or
// "a" (sound only). Its picture has a frame every 1001/30 ms and a key frame every 15, its sound 1024-sample AAC frames
// at 48 kHz; the samples come interleaved by time. B4S, 2026-12-09 (the video watchdog): decoders. The system's choice
// for video/avc is "c2.qti.avc.decoder" (hw=), by name only "c2.android.avc.decoder" (sw=; no OMX.google one), the sound
// "c2.android.aac.decoder". Modes: ok; never (takes 4 samples and gives nothing, a stuck decoder); late<ms> (nothing for
// <ms> after its start, then all); error (fails at its first output with AMEDIACODEC_ERROR_RECLAIMED, a positive code
// the loop took for a buffer index before); errorafter<n> (fails after n pictures); refuse (configure fails); none (no
// such decoder: the default, so a movie without hw=/sw= is playable but not decodable, as before).
constexpr u32 kFakeWidth = 1920, kFakeHeight = 1080, kFakeGop = 15, kFakeSlots = 4;
constexpr u32 kFakePcmBytes = 1024 * 2 * 2;
struct AMediaFormat {
    std::string mime;
    s64 duration_us = 0;
    s32 width = 0, height = 0, channels = 0, rate = 0;
};
struct AMediaExtractor {
    std::vector<AMediaFormat> tracks;
    u32 count[2] = {}, pos[2] = {};
    int kind[2] = {}; // 0 picture, 1 sound
    bool selected[2] = {};
};
struct AMediaDataSource {};
struct AMediaCodec {
    std::string name, mode;
    bool video = false, failed = false, format_sent = false;
    Clock::time_point started{};
    std::deque<std::pair<s64, bool>> pending; // samples queued, not yet decoded (time, end of stream)
    std::deque<AMediaCodecBufferInfo> ready;  // decoded, not yet dequeued
    u32 slots = 0, pictures = 0;
    u8 input[4096] = {};
};
namespace {
struct FakeModes {
    std::string hw = "none", sw = "none";
};
FakeModes g_modes; // the movie opened last (one movie at a time)
std::atomic<int> g_fake_live{0};
std::atomic<u32> g_hw_pictures{0}, g_sw_pictures{0};
std::vector<u8> g_picture(size_t(kFakeWidth) * kFakeHeight * 3 / 2, 0); // luma 0: not the skip clip's black (16)
std::vector<u8> g_pcm(kFakePcmBytes, 0);

bool ModeNumber(const std::string& mode, const char* prefix, long* n) {
    const size_t len = std::strlen(prefix);
    if (mode.compare(0, len, prefix) != 0 || mode.size() == len) {
        return false;
    }
    *n = std::atol(mode.c_str() + len);
    return true;
}
constexpr u32 FakeFrames(long ms) { // a picture at 0, 1001/30 ms, ...: those before `ms`
    return u32((ms * 30 + 1000) / 1001);
}
s64 FakeSampleUs(const AMediaExtractor* e, int track, u32 i) {
    return e->kind[track] == 0 ? s64(i) * 1001000 / 30 : s64(i) * 64000 / 3; // 1024 / 48000 s
}
int FakeNext(const AMediaExtractor* e) {
    int best = -1;
    for (int t = 0; t < int(e->tracks.size()); ++t) {
        if (e->selected[t] && e->pos[t] < e->count[t] &&
            (best < 0 || FakeSampleUs(e, t, e->pos[t]) < FakeSampleUs(e, best, e->pos[best]))) {
            best = t;
        }
    }
    return best;
}
AMediaCodec* FakeCodec(const char* name, bool video, const std::string& mode) {
    if (mode == "none") {
        return nullptr;
    }
    auto* c = new AMediaCodec{};
    c->name = name;
    c->video = video;
    c->mode = mode;
    ++g_fake_live;
    return c;
}
// The decoder's work: what was queued comes out (none while stuck, failed or not yet "late").
void FakeRun(AMediaCodec* c) {
    long late = 0;
    if (c->failed || c->mode == "never" ||
        (ModeNumber(c->mode, "late", &late) && Clock::now() - c->started < std::chrono::milliseconds(late))) {
        return;
    }
    while (!c->pending.empty()) {
        const auto [time, eos] = c->pending.front();
        c->pending.pop_front();
        --c->slots;
        const s32 size = eos ? 0 : c->video ? s32(g_picture.size()) : s32(kFakePcmBytes);
        c->ready.push_back({0, size, time, eos ? u32(AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) : 0u});
    }
}
} // namespace

extern "C" {
const char* AMEDIAFORMAT_KEY_CHANNEL_COUNT = "channel-count";
const char* AMEDIAFORMAT_KEY_CHANNEL_MASK = "channel-mask";
const char* AMEDIAFORMAT_KEY_COLOR_FORMAT = "color-format";
const char* AMEDIAFORMAT_KEY_DISPLAY_CROP = "crop";
const char* AMEDIAFORMAT_KEY_DURATION = "durationUs";
const char* AMEDIAFORMAT_KEY_HEIGHT = "height";
const char* AMEDIAFORMAT_KEY_LANGUAGE = "language";
const char* AMEDIAFORMAT_KEY_MIME = "mime";
const char* AMEDIAFORMAT_KEY_PCM_ENCODING = "pcm-encoding";
const char* AMEDIAFORMAT_KEY_SAMPLE_RATE = "sample-rate";
const char* AMEDIAFORMAT_KEY_STRIDE = "stride";
const char* AMEDIAFORMAT_KEY_WIDTH = "width";
AMediaCodec* AMediaCodec_createDecoderByType(const char* mime) {
    return std::strncmp(mime, "video/", 6) == 0 ? FakeCodec("c2.qti.avc.decoder", true, g_modes.hw)
                                                : FakeCodec("c2.android.aac.decoder", false, "ok");
}
AMediaCodec* AMediaCodec_createCodecByName(const char* name) {
    return std::strcmp(name, "c2.android.avc.decoder") == 0 ? FakeCodec(name, true, g_modes.sw) : nullptr;
}
media_status_t AMediaCodec_getName(AMediaCodec* c, char** out) {
    *out = strdup(c->name.c_str());
    return AMEDIA_OK;
}
void AMediaCodec_releaseName(AMediaCodec*, char* name) {
    std::free(name);
}
media_status_t AMediaCodec_configure(AMediaCodec* c, const AMediaFormat*, ANativeWindow*, AMediaCrypto*, uint32_t) {
    return c->mode == "refuse" ? AMEDIA_ERROR_UNKNOWN : AMEDIA_OK;
}
media_status_t AMediaCodec_start(AMediaCodec* c) {
    c->started = Clock::now();
    return AMEDIA_OK;
}
media_status_t AMediaCodec_stop(AMediaCodec*) {
    return AMEDIA_OK;
}
media_status_t AMediaCodec_delete(AMediaCodec* c) {
    --g_fake_live;
    delete c;
    return AMEDIA_OK;
}
media_status_t AMediaCodec_flush(AMediaCodec* c) {
    c->pending.clear();
    c->ready.clear();
    c->slots = 0;
    return AMEDIA_OK;
}
uint8_t* AMediaCodec_getInputBuffer(AMediaCodec* c, size_t, size_t* out_size) {
    *out_size = sizeof c->input;
    return c->input;
}
uint8_t* AMediaCodec_getOutputBuffer(AMediaCodec* c, size_t, size_t* out_size) {
    std::vector<u8>& data = c->video ? g_picture : g_pcm;
    *out_size = data.size();
    return data.data();
}
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec* c, int64_t) {
    if (c->failed) {
        return AMEDIACODEC_ERROR_RECLAIMED;
    }
    if (c->slots >= kFakeSlots) {
        return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    }
    return ssize_t(c->slots++);
}
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec* c, size_t, off_t, size_t, uint64_t time, uint32_t flags) {
    if (c->failed) {
        return AMEDIA_ERROR_UNKNOWN;
    }
    c->pending.push_back({s64(time), (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0});
    return AMEDIA_OK;
}
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec* c, AMediaCodecBufferInfo* info, int64_t) {
    long after = 0;
    if (c->failed || (c->mode == "error" && (!c->pending.empty() || !c->ready.empty())) ||
        (ModeNumber(c->mode, "errorafter", &after) && c->pictures >= u32(after))) {
        c->failed = true;
        return AMEDIACODEC_ERROR_RECLAIMED;
    }
    FakeRun(c);
    if (c->ready.empty()) {
        return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    }
    if (!c->format_sent) {
        c->format_sent = true;
        return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED;
    }
    *info = c->ready.front();
    c->ready.pop_front();
    if (info->size > 0 && c->video) {
        ++c->pictures;
        ++(c->name == "c2.qti.avc.decoder" ? g_hw_pictures : g_sw_pictures);
    }
    return 0;
}
AMediaFormat* AMediaCodec_getOutputFormat(AMediaCodec* c) {
    return c->video ? new AMediaFormat{"video/raw", 0, s32(kFakeWidth), s32(kFakeHeight), 0, 0}
                    : new AMediaFormat{"audio/raw", 0, 0, 0, 2, 48000};
}
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec*, size_t, bool) {
    return AMEDIA_OK;
}
AMediaDataSource* AMediaDataSource_new(void) {
    return new AMediaDataSource{};
}
void AMediaDataSource_delete(AMediaDataSource* s) {
    delete s;
}
void AMediaDataSource_setUserdata(AMediaDataSource*, void*) {}
void AMediaDataSource_setReadAt(AMediaDataSource*, AMediaDataSourceReadAt) {}
void AMediaDataSource_setGetSize(AMediaDataSource*, AMediaDataSourceGetSize) {}
void AMediaDataSource_setClose(AMediaDataSource*, AMediaDataSourceClose) {}
AMediaExtractor* AMediaExtractor_new(void) {
    return new AMediaExtractor{};
}
media_status_t AMediaExtractor_delete(AMediaExtractor* e) {
    delete e;
    return AMEDIA_OK;
}
media_status_t AMediaExtractor_setDataSourceFd(AMediaExtractor* e, int fd, off64_t, off64_t length) {
    char text[128] = {};
    if (length <= 0 || pread(fd, text, sizeof text - 1, 0) <= 0) {
        return AMEDIA_ERROR_UNKNOWN;
    }
    char kind[8] = {};
    long ms = 0, sound_ms = -1;
    if (std::sscanf(text, "FAKEMP4 %7s %ld %ld", kind, &ms, &sound_ms) < 2) {
        return AMEDIA_ERROR_UNKNOWN;
    }
    g_modes = {};
    for (auto [key, mode] : {std::pair{"hw=", &g_modes.hw}, std::pair{"sw=", &g_modes.sw}}) {
        if (const char* at = std::strstr(text, key)) {
            char value[32] = {};
            std::sscanf(at + 3, "%31s", value);
            *mode = value;
        }
    }
    const long sound = sound_ms >= 0 ? sound_ms : ms;
    if (std::strchr(kind, 'v')) {
        e->count[e->tracks.size()] = FakeFrames(ms);
        e->kind[e->tracks.size()] = 0;
        e->tracks.push_back({"video/avc", ms * 1000, s32(kFakeWidth), s32(kFakeHeight), 0, 0});
    }
    if (std::strchr(kind, 'a')) {
        e->count[e->tracks.size()] = u32(sound * 48 / 1024);
        e->kind[e->tracks.size()] = 1;
        e->tracks.push_back({"audio/mp4a-latm", sound * 1000, 0, 0, 6, 48000});
    }
    return AMEDIA_OK;
}
media_status_t AMediaExtractor_setDataSourceCustom(AMediaExtractor*, AMediaDataSource*) {
    return AMEDIA_ERROR_UNKNOWN;
}
size_t AMediaExtractor_getTrackCount(AMediaExtractor* e) {
    return e->tracks.size();
}
AMediaFormat* AMediaExtractor_getTrackFormat(AMediaExtractor* e, size_t i) {
    return new AMediaFormat(e->tracks.at(i));
}
media_status_t AMediaExtractor_selectTrack(AMediaExtractor* e, size_t i) {
    e->selected[i] = true;
    return AMEDIA_OK;
}
ssize_t AMediaExtractor_readSampleData(AMediaExtractor* e, uint8_t* buffer, size_t capacity) {
    const int t = FakeNext(e);
    if (t < 0 || capacity < 16) {
        return -1;
    }
    std::memset(buffer, 0, 16);
    buffer[0] = u8(t);
    std::memcpy(buffer + 4, &e->pos[t], sizeof e->pos[t]);
    return 16;
}
int AMediaExtractor_getSampleTrackIndex(AMediaExtractor* e) {
    return FakeNext(e);
}
int64_t AMediaExtractor_getSampleTime(AMediaExtractor* e) {
    const int t = FakeNext(e);
    return t < 0 ? -1 : FakeSampleUs(e, t, e->pos[t]);
}
bool AMediaExtractor_advance(AMediaExtractor* e) {
    const int t = FakeNext(e);
    if (t >= 0) {
        ++e->pos[t];
    }
    return FakeNext(e) >= 0;
}
media_status_t AMediaExtractor_seekTo(AMediaExtractor* e, int64_t us, SeekMode) { // as SEEK_PREVIOUS_SYNC
    for (int t = 0; t < int(e->tracks.size()); ++t) {
        u32 i = e->kind[t] == 0 ? u32(us * 30 / 1001000) : u32(us * 3 / 64000);
        if (e->kind[t] == 0) {
            i -= i % kFakeGop;
        }
        e->pos[t] = std::min(i, e->count[t]);
    }
    return AMEDIA_OK;
}
ssize_t AMediaExtractor_getSampleSize(AMediaExtractor* e) {
    return FakeNext(e) < 0 ? -1 : 16;
}
media_status_t AMediaFormat_delete(AMediaFormat* f) {
    delete f;
    return AMEDIA_OK;
}
bool AMediaFormat_getInt32(AMediaFormat* f, const char* name, int32_t* out) {
    const std::map<std::string, s32> v{{"width", f->width}, {"height", f->height}, {"channel-count", f->channels},
                                       {"sample-rate", f->rate}};
    const auto it = v.find(name);
    if (it == v.end() || !it->second) {
        return false;
    }
    *out = it->second;
    return true;
}
bool AMediaFormat_getInt64(AMediaFormat* f, const char* name, int64_t* out) {
    if (std::strcmp(name, "durationUs") != 0) {
        return false;
    }
    *out = f->duration_us;
    return true;
}
bool AMediaFormat_getBuffer(AMediaFormat*, const char*, void**, size_t*) {
    return false;
}
bool AMediaFormat_getString(AMediaFormat* f, const char* name, const char** out) {
    if (std::strcmp(name, "mime") != 0) {
        return false;
    }
    *out = f->mime.c_str();
    return true;
}
bool AMediaFormat_getRect(AMediaFormat*, const char*, int32_t*, int32_t*, int32_t*, int32_t*) {
    return false;
}
void AMediaFormat_setInt32(AMediaFormat*, const char*, int32_t) {}
}

// ---- the game's side ----
namespace {

int failures;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("FAIL: " __VA_ARGS__);                                                                         \
            std::printf("\n");                                                                                         \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

u64 NowMs() {
    return u64(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}

// The game's allocators (uMovie's 0xb3d3b0..0xb3d430): aligned host memory here.
u64 Allocate(u64, u64 align, u64 size, u64, u64, u64) {
    return u64(std::aligned_alloc(std::max<u64>(align, 16), (size + 255) / 256 * 256));
}
u64 Deallocate(u64, u64 mem, u64, u64, u64, u64) {
    std::free(reinterpret_cast<void*>(mem));
    return 0;
}

constexpr int kRing = 20; // uMovie's ring of copied pictures

// uMovie (eboot v1.02), as far as the player sees it.
struct Movie {
    std::string path;
    bool sound = false, loop = false; // +0x1d1 (the manager's [+0x183]), +0x7c
    AvPlayerHandle h = nullptr;
    std::atomic<int> state{0};
    int decode = 0, draw = 0; // +0x84, +0x80
    u64 ring[kRing] = {};
    bool prefilled = false; // +0x7d
    u64 play_base = 0;      // our ms when its clock started (0xb3c660)
    std::atomic<u64> last_picture{0}, last_sound{0};
    std::atomic<u32> pictures{0}, chunks{0}, events_play{0}, events_stop{0};
    std::atomic<bool> sound_stop{false};
    std::thread sound_thread;
    // B4S, 2026-12-09 (watchdog checks): the pictures' and sound chunks' times as fetched, black pictures (the skip
    // clip's luma 16; the fake decoders' pictures are 0), when the first picture came (ms after t0).
    std::vector<u64> picture_ts, sound_ts; // the sound's: its thread's until joined
    u32 black = 0;
    u64 t0 = 0, first_picture_ms = 0;

    static u64 Event(u64 object, u64 event, u64, u64, u64, u64) {
        auto* m = reinterpret_cast<Movie*>(object);
        if (event == u64(AvPlayerEvents::StatePlay)) {
            ++m->events_play;
        } else if (event == u64(AvPlayerEvents::StateStop)) {
            ++m->events_stop;
        } else if (event == u64(AvPlayerEvents::StateReady)) { // 0xb3d4e0
            const s32 n = StreamCount(m->h);
            for (s32 i = 0; i < n; ++i) {
                AvPlayerStreamInfo info{};
                GetStreamInfo(m->h, u32(i), &info);
                if (info.type == AvPlayerStreamType::Audio && !m->sound) {
                    DisableStream(m->h, u32(i));
                } else {
                    EnableStream(m->h, u32(i));
                }
            }
            Start(m->h);
            m->state = 3;
        }
        return 0;
    }

    bool Full() const {
        return (decode + 3) % kRing == draw;
    }
    bool Fetch() { // one picture into the ring
        AvPlayerFrameInfoEx info{};
        if (!GetVideoDataEx(h, &info)) {
            return false;
        }
        ring[decode] = info.timestamp;
        decode = (decode + 1) % kRing;
        last_picture = info.timestamp;
        if (picture_ts.empty()) {
            first_picture_ms = NowMs() - t0;
        }
        picture_ts.push_back(info.timestamp);
        black += static_cast<const u8*>(info.p_data)[0] == 16;
        ++pictures;
        return true;
    }
    void SoundThread() { // 0xb3d980 / 0xb3da40
        while (!sound_stop) {
            if (last_sound > last_picture + 165) {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
                continue;
            }
            AvPlayerFrameInfo info{};
            if (IsActive(h) && GetAudioData(h, &info)) {
                last_sound = info.timestamp;
                sound_ts.push_back(info.timestamp);
                ++chunks;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
        }
    }
    void Open() { // 0xb3add0
        AvPlayerInitData init{};
        // Stored as the API's types, called back through b4s_guest_call with their own (as guest code is).
        const auto fn = [](u64 (*f)(u64, u64, u64, u64, u64, u64)) { return reinterpret_cast<void (*)()>(f); };
        init.memory_replacement.object_ptr = this;
        init.memory_replacement.allocate = reinterpret_cast<AvPlayerAllocate>(fn(&Allocate));
        init.memory_replacement.deallocate = reinterpret_cast<AvPlayerDeallocate>(fn(&Deallocate));
        init.memory_replacement.allocate_texture = reinterpret_cast<AvPlayerAllocateTexture>(fn(&Allocate));
        init.memory_replacement.deallocate_texture = reinterpret_cast<AvPlayerDeallocateTexture>(fn(&Deallocate));
        init.event_replacement.object_ptr = this;
        init.event_replacement.event_callback = reinterpret_cast<AvPlayerEventCallback>(fn(&Event));
        init.num_output_video_framebuffers = 8;
        h = Init(&init);
        if (sound) {
            sound_thread = std::thread([this] { SoundThread(); });
        }
        if (AddSource(h, path.c_str()) != 0) {
            state = 9;
            return;
        }
        SetLooping(h, loop);
        state = 2;
    }
    void Close() { // 0xb3ab00
        sound_stop = true;
        if (sound_thread.joinable()) {
            sound_thread.join();
        }
        if (h) {
            Libraries::AvPlayer::Close(h);
            h = nullptr;
        }
        state = 10;
    }
    void Draw(u64 now) { // 0xb3c800, simplified: the shown picture moves on once it is a frame late
        if (state != 5) {
            return;
        }
        const u64 clock = now - play_base;
        if (clock <= ring[draw] + 33) {
            return;
        }
        int to = -1;
        for (int k = (draw + 1) % kRing; k != decode; k = (k + 1) % kRing) {
            to = k;
            if (ring[k] >= clock) {
                break;
            }
        }
        if (to >= 0) {
            draw = to;
        }
    }
    void Update(u64 now) { // 0xb3ac00
        switch (state.load()) {
        case 1:
            Open();
            break;
        case 3: // 0xb3d6b0
            if (prefilled) {
                state = 4;
            } else if (!IsActive(h)) {
                state = 9;
            } else if (!Full() && Fetch() && Full()) {
                prefilled = true;
                Pause(h);
            }
            break;
        case 5: // 0xb3b160
            if (IsActive(h)) {
                if (!Full()) {
                    Fetch();
                }
            } else if ((draw + 1) % kRing == decode) {
                state = 9;
            }
            break;
        case 8:
        case 9:
            Close();
            break;
        case 10:
            state = 0;
            break;
        default:
            break;
        }
        Draw(now);
    }
    void Play(u64 now) { // 0xb3c660
        if (state == 4) {
            Resume(h);
            play_base = now;
            state = 5;
        }
    }
};

// The movie manager (0x9874e0) with its uMovie; true once it is done (state 7) within `limit_ms`. `stuck` gets the
// state it was in at the end.
struct Result {
    bool done = false;
    int manager = 0;
    u64 ms = 0;
    u32 pictures = 0, chunks = 0, play_events = 0, stop_events = 0;
    int movie_state = 0;
    std::vector<u64> picture_ts, sound_ts; // B4S, 2026-12-09 (watchdog checks)
    u32 black = 0;
    u64 first_picture_ms = 0;
    int live_after_shutdown = -1; // decoders open right after b4s_avplayer_shutdown (shutdown_at_ms)
};
// B4S, 2026-12-09: `shutdown_at_ms`: the game ends then (b4s_avplayer_shutdown, as on SDL's quit).
Result Manager(const std::string& guest, bool sound, bool loop, u64 limit_ms, u64 stop_after_ms = 0,
               u64 shutdown_at_ms = 0) {
    Result r;
    Movie m;
    m.path = guest;
    m.sound = sound;
    m.loop = loop;
    int state = 0;
    bool resource = false;
    const u64 t0 = NowMs();
    m.t0 = t0;
    while (NowMs() - t0 < limit_ms) {
        const u64 now = NowMs();
        if (shutdown_at_ms && r.live_after_shutdown < 0 && now - t0 >= shutdown_at_ms) {
            b4s_avplayer_shutdown(300);
            r.live_after_shutdown = g_live_codecs.load();
        }
        switch (state) {
        case 0: { // 0x986f90: the rMovieOnDisk resource (the file opened, its path kept, closed)
            const int64_t fd = runtime_file_open(guest.c_str(), 0, 0);
            resource = fd >= 0;
            if (resource) {
                // B4S, 2026-12-09: the loader thread takes the file's size and fails an empty file (0xdc830d, 0xdc8316).
                alignas(8) unsigned char st[120] = {}; // pcport's GuestStat (FreeBSD layout): the size at +72
                int64_t size = 0;
                resource = runtime_file_fstat(int(fd), st) == 0 && (std::memcpy(&size, st + 72, 8), size > 0);
                runtime_file_close(int(fd));
            }
            state = 1;
            break;
        }
        case 1: // waits for the resource's "loaded" flag; a failed one never gets it
            if (resource) {
                state = 2;
            }
            break;
        case 2: // 0x9873a0
            m.state = 1;
            state = 3;
            break;
        case 3:
            state = 5;
            break;
        case 5: // 0x9879a0
            if (m.state == 4) {
                m.Play(now);
            } else if (m.state == 5) {
                state = 6;
            }
            break;
        case 6: // 0x987b10
            if (m.state == 0 || m.state == 4) {
                state = 7;
            } else if (stop_after_ms && now - t0 >= stop_after_ms && m.state == 5) {
                m.state = 8; // the scene ends it (a menu left)
            }
            break;
        default:
            break;
        }
        m.Update(now);
        if (state == 7) {
            r.done = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33)); // the game's 30 updates a second
    }
    r.ms = NowMs() - t0;
    r.manager = state;
    r.movie_state = m.state;
    if (m.h) {
        m.Close();
    } else {
        m.sound_stop = true;
        if (m.sound_thread.joinable()) {
            m.sound_thread.join();
        }
    }
    r.pictures = m.pictures;
    r.chunks = m.chunks;
    r.play_events = m.events_play;
    r.stop_events = m.events_stop;
    r.picture_ts = m.picture_ts;
    r.sound_ts = m.sound_ts;
    r.black = m.black;
    r.first_picture_ms = m.first_picture_ms;
    std::printf("  %-48s sound %-3s loop %-3s -> manager state %d (%s) after %llu ms; uMovie state %d; %u pictures, "
                "%u sound chunks; events play %u stop %u\n",
                guest.c_str(), sound ? "on" : "off", loop ? "on" : "off", r.manager, r.done ? "done" : "NOT done",
                static_cast<unsigned long long>(r.ms), r.movie_state, r.pictures, r.chunks, r.play_events,
                r.stop_events);
    return r;
}

// AddSource alone: its result and what the game would see.
struct Opened {
    s32 rc = 0;
    s32 streams = 0;
    u64 duration = 0;
    u32 width = 0, height = 0;
};
Opened Open(const std::string& guest) {
    AvPlayerInitData init{};
    init.num_output_video_framebuffers = 8;
    const AvPlayerHandle h = Init(&init);
    Opened o;
    o.rc = AddSource(h, guest.c_str());
    if (o.rc == 0) {
        o.streams = StreamCount(h);
        for (s32 i = 0; i < o.streams; ++i) {
            AvPlayerStreamInfo info{};
            GetStreamInfo(h, u32(i), &info);
            o.duration = std::max(o.duration, info.duration);
            if (info.type == AvPlayerStreamType::Video) {
                o.width = info.details.video.width;
                o.height = info.details.video.height;
            }
        }
    }
    Close(h);
    return o;
}

void Write(const std::string& path, const std::string& text) {
    std::ofstream(path, std::ios::binary) << text;
}

// ---- B4S, 2026-12-09: the video watchdog ----
bool Increasing(const std::vector<u64>& v) {
    for (size_t i = 1; i < v.size(); ++i) {
        if (v[i] <= v[i - 1]) {
            return false;
        }
    }
    return true;
}

// One movie through the model with the fake decoders: the watchdog's steps, what each decoder gave, and the checks every
// case shares (no decoder left open, pictures and sound handed in order, each once).
Result Watch(const std::string& guest, bool sound, bool loop = false, u64 limit_ms = 12000, u64 stop_after_ms = 0,
             u64 shutdown_at_ms = 0) {
    g_hw_pictures = 0;
    g_sw_pictures = 0;
    g_watchdog_retries = 0;
    g_watchdog_skips = 0;
    const Result r = Manager(guest, sound, loop, limit_ms, stop_after_ms, shutdown_at_ms);
    std::printf("    watchdog: %u retries, %u skip clips; decoded pictures: system's decoder %u, software %u; first "
                "picture after %llu ms (time %llu), %u black; decoders open after close %d (fake %d)\n",
                g_watchdog_retries.load(), g_watchdog_skips.load(), g_hw_pictures.load(), g_sw_pictures.load(),
                static_cast<unsigned long long>(r.first_picture_ms),
                static_cast<unsigned long long>(r.picture_ts.empty() ? 0 : r.picture_ts[0]), r.black,
                g_live_codecs.load(), g_fake_live.load());
    CHECK(g_live_codecs == 0 && g_fake_live == 0, "%s: decoders left open (%d, fake %d)", guest.c_str(),
          g_live_codecs.load(), g_fake_live.load());
    CHECK(Increasing(r.picture_ts), "%s: pictures not in order or given twice", guest.c_str());
    CHECK(Increasing(r.sound_ts), "%s: sound not in order or given twice", guest.c_str());
    return r;
}

void WatchdogChecks(const std::string& base) {
    const u64 limit = WatchdogMs();
    std::printf("video watchdog (B4S_MOVIE_WATCHDOG on, limit %llu ms):\n", static_cast<unsigned long long>(limit));
    constexpr u32 kFrames = FakeFrames(2000); // the 2 s movies' pictures
    constexpr u32 kMinShown = kFrames * 85 / 100;
    // A working decoder, and one whose first picture comes after 1.5 s (within the limit): no step.
    Result r = Watch(base + "wd-ok.mp4", true);
    CHECK(r.done && !g_watchdog_retries && !g_watchdog_skips && !g_sw_pictures && g_hw_pictures >= kFrames - 1 &&
              r.pictures >= kMinShown && !r.black && r.picture_ts[0] == 0 && r.first_picture_ms < 1000 && r.chunks,
          "wd-ok: the working decoder did not play the movie");
    r = Watch(base + "wd-late.mp4", true);
    CHECK(r.done && !g_watchdog_retries && !g_watchdog_skips && !g_sw_pictures && g_hw_pictures >= kFrames - 1 &&
              r.pictures >= kMinShown && r.first_picture_ms >= 1400 && r.first_picture_ms < limit,
          "wd-late: a decoder late within the limit was replaced or did not play (first picture after %llu ms)",
          static_cast<unsigned long long>(r.first_picture_ms));
    // No picture in the limit, a failure at the first output, a refused configure, no such decoder: the software one
    // plays the movie from its start.
    for (const char* name : {"wd-never.mp4", "wd-error.mp4", "wd-refuse.mp4", "wd-nohw.mp4"}) {
        const bool stuck = !std::strcmp(name, "wd-never.mp4");
        for (const bool sound : {true, false}) {
            if (!sound && !stuck) {
                continue;
            }
            r = Watch(base + name, sound);
            CHECK(r.done && g_watchdog_retries == 1 && !g_watchdog_skips && !g_hw_pictures &&
                      g_sw_pictures >= kFrames - 1 && r.pictures >= kMinShown && !r.black && r.picture_ts[0] == 0 &&
                      (!sound || r.chunks),
                  "%s (sound %d): not played by the software decoder from its start", name, sound);
            CHECK(stuck ? r.first_picture_ms + 100 >= limit && r.first_picture_ms < limit + 1500
                        : r.first_picture_ms < 1500,
                  "%s: first picture after %llu ms", name, static_cast<unsigned long long>(r.first_picture_ms));
        }
    }
    // A decoder that fails after 40 pictures: the software one goes on from there, nothing given twice, no hole.
    r = Watch(base + "wd-midfail.mp4", true);
    constexpr u32 kFrames3 = FakeFrames(3000);
    CHECK(r.done && g_watchdog_retries == 1 && !g_watchdog_skips && g_hw_pictures == 40 && g_sw_pictures > 0 &&
              r.pictures >= kFrames3 * 85 / 100 && !r.black && !r.picture_ts.empty() && r.picture_ts.back() >= 2900,
          "wd-midfail: the movie did not go on with the software decoder (%u pictures, last at %llu ms)", r.pictures,
          static_cast<unsigned long long>(r.picture_ts.empty() ? 0 : r.picture_ts.back()));
    // The software decoder stuck too, or none: the skip clip after the limit(s), and the game moves on.
    for (const bool sound : {true, false}) {
        r = Watch(base + "wd-allnever.mp4", sound);
        CHECK(r.done && g_watchdog_retries == 1 && g_watchdog_skips == 1 && r.pictures == kSkipFrames &&
                  r.black == kSkipFrames && r.first_picture_ms + 200 >= 2 * limit && r.first_picture_ms < 2 * limit + 1500,
              "wd-allnever (sound %d): not the skip clip after two limits (%u pictures, %u black, first after %llu ms)",
              sound, r.pictures, r.black, static_cast<unsigned long long>(r.first_picture_ms));
    }
    r = Watch(base + "wd-nosw.mp4", true);
    CHECK(r.done && !g_watchdog_retries && g_watchdog_skips == 1 && r.pictures == kSkipFrames && r.black == kSkipFrames &&
              r.first_picture_ms + 100 >= limit && r.first_picture_ms < limit + 1500,
          "wd-nosw: not the skip clip after one limit");
    // A looping one (a menu's background): the clip loops until the scene closes it.
    r = Watch(base + "wd-loop.mp4", false, true, 9000, 7000);
    CHECK(r.done && g_watchdog_skips == 1 && r.pictures > 2 * kSkipFrames && r.black == r.pictures,
          "wd-loop: the clip did not loop (%u pictures, %u black)", r.pictures, r.black);
    // The game ends while a movie plays: every decoder given back at once.
    r = Watch(base + "wd-shutdown.mp4", true, false, 1600, 0, 1200);
    CHECK(r.live_after_shutdown == 0 && r.pictures > 0, "wd-shutdown: %d decoders open after b4s_avplayer_shutdown",
          r.live_after_shutdown);
}

// B4S_MOVIE_WATCHDOG=off: as before, a stuck or failing decoder leaves the game waiting (and the failure's code is no
// longer read as a buffer).
void WatchdogOffChecks(const std::string& base) {
    std::printf("video watchdog off:\n");
    for (const char* name : {"wd-never.mp4", "wd-error.mp4"}) {
        const Result r = Watch(base + name, true, false, 4000);
        CHECK(!r.done && r.manager == 5 && !r.pictures && !g_watchdog_retries && !g_watchdog_skips,
              "off: %s: manager state %d, %u pictures (the model expects the old hang in 5)", name, r.manager,
              r.pictures);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <empty work dir>\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string root = argv[1], app0 = root + "/app0", movie = app0 + "/nativePS4/movie", user = root + "/user";
    for (const std::string& d : {app0, app0 + "/nativePS4", movie, user}) {
        mkdir(d.c_str(), 0755);
    }
    Write(movie + "/op_01.mp4", "FAKEMP4 av 110442\n");  // a movie of the game (playable here, not decodable)
    Write(movie + "/empty.mp4", "");                      // a 0-byte stub
    Write(movie + "/junk.mp4", "not a movie at all\n");   // a file MediaExtractor rejects
    Write(movie + "/oneframe.mp4", "FAKEMP4 av 33 hw=ok\n"); // a playable stub: one picture
    Write(movie + "/nopicture.mp4", "FAKEMP4 a 5000\n"); // sound only
    Write(movie + "/oneframe-sound.mp4", "FAKEMP4 av 33 5000 hw=ok\n"); // one picture, 5 s of sound
    Write(movie + "/RenderTargetTexture_ps4.rtex", "RTX");
    // B4S, 2026-12-09: movies for the video watchdog (fake decoders: the fake NDK layer above).
    Write(movie + "/wd-ok.mp4", "FAKEMP4 av 2000 hw=ok sw=ok\n");
    Write(movie + "/wd-late.mp4", "FAKEMP4 av 2000 hw=late1500 sw=ok\n");
    Write(movie + "/wd-never.mp4", "FAKEMP4 av 2000 hw=never sw=ok\n");
    Write(movie + "/wd-error.mp4", "FAKEMP4 av 2000 hw=error sw=ok\n");
    Write(movie + "/wd-refuse.mp4", "FAKEMP4 av 2000 hw=refuse sw=ok\n");
    Write(movie + "/wd-nohw.mp4", "FAKEMP4 av 2000 hw=none sw=ok\n");
    Write(movie + "/wd-midfail.mp4", "FAKEMP4 av 3000 hw=errorafter40 sw=ok\n");
    Write(movie + "/wd-allnever.mp4", "FAKEMP4 av 2000 hw=never sw=never\n");
    Write(movie + "/wd-nosw.mp4", "FAKEMP4 av 2000 hw=never sw=none\n");
    Write(movie + "/wd-loop.mp4", "FAKEMP4 av 2000 hw=never sw=never\n");
    Write(movie + "/wd-shutdown.mp4", "FAKEMP4 av 6000 hw=ok sw=ok\n");

    const std::string base = "/app0/nativePS4/movie/";
    failures += movie_file_test(app0.c_str(), user.c_str()); // also the file layer's mounts
    if (!WatchdogOn()) { // B4S, 2026-12-09: the B4S_MOVIE_WATCHDOG=off run
        WatchdogOffChecks(base);
        std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
        return failures ? 1 : 0;
    }
    const bool skip = runtime_file_movie_skip() != 0;
    std::printf("AvPlayer: B4S_MOVIE_MISSING=%s\n", skip ? "skip" : "off");

    // AddSource: the game's movie untouched either way; the rest the skip clip, or failing / playing as before.
    Opened o = Open(base + "op_01.mp4");
    CHECK(o.rc == 0 && o.streams == 2 && o.duration == 110442, "op_01: rc %d, %d streams, %llu ms", o.rc, o.streams,
          static_cast<unsigned long long>(o.duration));
    for (const char* name : {"evs000_001_50.mp4", "empty.mp4", "junk.mp4"}) {
        o = Open(base + name);
        if (skip) {
            CHECK(o.rc == 0 && o.streams == 2 && o.duration == kSkipMs && o.width == 1920 && o.height == 1088,
                  "skip: %s is not the skip clip (rc %d, %d streams, %llu ms, %ux%u)", name, o.rc, o.streams,
                  static_cast<unsigned long long>(o.duration), o.width, o.height);
        } else {
            CHECK(o.rc == -1, "off: %s: AddSource %d, not -1", name, o.rc);
        }
    }
    o = Open(base + "oneframe.mp4");
    CHECK(skip ? o.duration == kSkipMs && o.streams == 2 : o.rc == 0 && o.duration == 33, "oneframe: %llu ms",
          static_cast<unsigned long long>(o.duration));
    o = Open(base + "oneframe-sound.mp4");
    CHECK(skip ? o.duration == kSkipMs && o.streams == 2 : o.rc == 0 && o.duration == 5000, "oneframe-sound: %llu ms",
          static_cast<unsigned long long>(o.duration));
    o = Open(base + "nopicture.mp4");
    CHECK(skip ? o.duration == kSkipMs && o.width == 1920 : o.rc == 0 && o.streams == 1, "nopicture: %d streams",
          o.streams);

    // The game's flow.
    std::printf("model of the game's movie code:\n");
    if (skip) {
        for (const char* name : {"evs000_001_50.mp4", "empty.mp4", "junk.mp4", "oneframe.mp4", "oneframe-sound.mp4"}) {
            for (const bool sound : {true, false}) {
                const Result r = Manager(base + name, sound, false, 5000);
                CHECK(r.done && r.ms >= 900 && r.ms <= 3000, "skip: %s (sound %d) did not end in 0.9-3 s", name, sound);
                CHECK(r.pictures == kSkipFrames, "skip: %s: %u pictures, not %u", name, r.pictures, kSkipFrames);
                CHECK(r.play_events == 1 && r.stop_events >= 1, "skip: %s: events play %u stop %u", name, r.play_events,
                      r.stop_events);
                CHECK(!sound || r.chunks >= 1, "skip: %s: no sound taken", name);
            }
        }
        // A menu's background (looping, no sound): pictures until the scene ends it, then closed cleanly.
        const Result r = Manager(base + "gl-bg_00.mp4", false, true, 4000, 2500);
        CHECK(r.done && r.pictures > 2 * kSkipFrames, "skip: looping clip: %u pictures, done %d", r.pictures, r.done);
        const u64 pcm = g_movie_pcm;
        std::printf("  movie sound handed to the runtime (B4S_MOVIE_SOUND=clock only): %llu bytes\n",
                    static_cast<unsigned long long>(pcm));
        WatchdogChecks(base); // B4S, 2026-12-09
    } else {
        Result r = Manager(base + "evs000_001_50.mp4", true, false, 2500);
        CHECK(!r.done && r.manager == 1, "off: missing movie: manager state %d (the model expects a hang in 1)",
              r.manager);
        r = Manager(base + "empty.mp4", true, false, 2500); // B4S, 2026-12-09: the loader fails it (0xdc8316)
        CHECK(!r.done && r.manager == 1, "off: empty.mp4: manager state %d (the model expects a hang in 1)", r.manager);
        r = Manager(base + "oneframe.mp4", true, false, 2500);
        CHECK(!r.done && r.manager == 5 && r.movie_state == 0,
              "off: oneframe.mp4: manager state %d, uMovie %d (the model expects a hang in 5 with uMovie idle)", r.manager,
              r.movie_state);
    }
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
