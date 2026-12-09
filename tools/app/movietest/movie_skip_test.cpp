// B4S-Android (GPL-2.0-or-later): a Linux PC test of the missing-movie path (B4S_MOVIE_MISSING, 2026-12-09):
// runtime/gpu/compat/avplayer_android.cpp (the AvPlayer, built standalone over a fake NDK media layer, fakendk/) and
// runtime/pcport/runtime_file.c (movie_file_host.c), driven by a model of the game's movie code as read in the eboot
// (v1.02): uMovie's states (0xb3ac00: 1 open 0xb3add0, 2 wait for StateReady 0xb3d4e0, 3 prefill 0xb3d6b0, 4 ready,
// 5 play 0xb3b160, 8/9 close 0xb3ab00, 10 idle), its 20-slot ring and draw (0xb3c800), its sound thread (0xb3da40:
// sound up to 165 ms past the last picture), and the movie manager's (0x9874e0: 0 resource request 0x986f90, 1 wait
// for the rMovieOnDisk resource, 2 make uMovie 0x9873a0, 3 -> 5, 5 wait for uMovie ready/playing 0x9879a0, 6 wait
// for its end 0x987b10, 7 done). The model is our reading of the code, not the game; the phone has the last word.
//
//   tools/app/movietest/run.sh   (builds this, runs it with B4S_MOVIE_MISSING unset and =off)
//
// Checks, by B4S_MOVIE_MISSING (unset = skip):
//   skip: a missing, empty, unreadable, picture-less or < 1 s movie opens as the 600 ms skip clip (2 streams, 1920x1088
//         frames) and the model's manager reaches "done" in ~1-2 s, sound on or off; a looping skip clip (a menu's
//         background) keeps delivering pictures until closed; a normal movie is untouched (its own streams).
//   off:  AddSource fails as before, and the model shows the hangs: a missing file stops the manager in state 1 (the
//         resource), an empty file in state 5 (uMovie never ready), a playable movie too short to fill the prefill
//         in state 5 as well.
// No game data: the "movies" are small text files the fake extractor understands ("FAKEMP4 <kind> <ms>").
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

// ---- a fake NDK media layer: "FAKEMP4 av <ms>" (picture and sound), "FAKEMP4 a <ms>" (sound only); no decoders ----
struct AMediaFormat {
    std::string mime;
    s64 duration_us = 0;
    s32 width = 0, height = 0, channels = 0, rate = 0;
};
struct AMediaExtractor {
    std::vector<AMediaFormat> tracks;
};
struct AMediaDataSource {};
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
AMediaCodec* AMediaCodec_createDecoderByType(const char*) {
    return nullptr;
}
media_status_t AMediaCodec_configure(AMediaCodec*, const AMediaFormat*, ANativeWindow*, AMediaCrypto*, uint32_t) {
    return AMEDIA_ERROR_UNSUPPORTED;
}
media_status_t AMediaCodec_start(AMediaCodec*) {
    return AMEDIA_ERROR_UNSUPPORTED;
}
media_status_t AMediaCodec_stop(AMediaCodec*) {
    return AMEDIA_OK;
}
media_status_t AMediaCodec_delete(AMediaCodec*) {
    return AMEDIA_OK;
}
media_status_t AMediaCodec_flush(AMediaCodec*) {
    return AMEDIA_OK;
}
uint8_t* AMediaCodec_getInputBuffer(AMediaCodec*, size_t, size_t*) {
    return nullptr;
}
uint8_t* AMediaCodec_getOutputBuffer(AMediaCodec*, size_t, size_t*) {
    return nullptr;
}
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec*, int64_t) {
    return -1;
}
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec*, size_t, off_t, size_t, uint64_t, uint32_t) {
    return AMEDIA_OK;
}
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec*, AMediaCodecBufferInfo*, int64_t) {
    return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
}
AMediaFormat* AMediaCodec_getOutputFormat(AMediaCodec*) {
    return new AMediaFormat{};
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
    char text[64] = {};
    if (length <= 0 || pread(fd, text, sizeof text - 1, 0) <= 0) {
        return AMEDIA_ERROR_UNKNOWN;
    }
    char kind[8] = {};
    long ms = 0, sound_ms = -1;
    if (std::sscanf(text, "FAKEMP4 %7s %ld %ld", kind, &ms, &sound_ms) < 2) {
        return AMEDIA_ERROR_UNKNOWN;
    }
    if (std::strchr(kind, 'v')) {
        e->tracks.push_back({"video/avc", ms * 1000, 1920, 1080, 0, 0});
    }
    if (std::strchr(kind, 'a')) {
        e->tracks.push_back({"audio/mp4a-latm", (sound_ms >= 0 ? sound_ms : ms) * 1000, 0, 0, 6, 48000});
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
media_status_t AMediaExtractor_selectTrack(AMediaExtractor*, size_t) {
    return AMEDIA_OK;
}
ssize_t AMediaExtractor_readSampleData(AMediaExtractor*, uint8_t*, size_t) {
    return -1;
}
int AMediaExtractor_getSampleTrackIndex(AMediaExtractor*) {
    return -1;
}
int64_t AMediaExtractor_getSampleTime(AMediaExtractor*) {
    return -1;
}
bool AMediaExtractor_advance(AMediaExtractor*) {
    return false;
}
media_status_t AMediaExtractor_seekTo(AMediaExtractor*, int64_t, SeekMode) {
    return AMEDIA_OK;
}
ssize_t AMediaExtractor_getSampleSize(AMediaExtractor*) {
    return -1;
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
};
Result Manager(const std::string& guest, bool sound, bool loop, u64 limit_ms, u64 stop_after_ms = 0) {
    Result r;
    Movie m;
    m.path = guest;
    m.sound = sound;
    m.loop = loop;
    int state = 0;
    bool resource = false;
    const u64 t0 = NowMs();
    while (NowMs() - t0 < limit_ms) {
        const u64 now = NowMs();
        switch (state) {
        case 0: { // 0x986f90: the rMovieOnDisk resource (the file opened, its path kept, closed)
            const int64_t fd = runtime_file_open(guest.c_str(), 0, 0);
            resource = fd >= 0;
            if (resource) {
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
    Write(movie + "/oneframe.mp4", "FAKEMP4 av 33\n");   // a playable stub: one picture
    Write(movie + "/nopicture.mp4", "FAKEMP4 a 5000\n"); // sound only
    Write(movie + "/oneframe-sound.mp4", "FAKEMP4 av 33 5000\n"); // one picture, 5 s of sound
    Write(movie + "/RenderTargetTexture_ps4.rtex", "RTX");

    failures += movie_file_test(app0.c_str(), user.c_str());
    const bool skip = runtime_file_movie_skip() != 0;
    std::printf("AvPlayer: B4S_MOVIE_MISSING=%s\n", skip ? "skip" : "off");

    const std::string base = "/app0/nativePS4/movie/";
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
    } else {
        Result r = Manager(base + "evs000_001_50.mp4", true, false, 2500);
        CHECK(!r.done && r.manager == 1, "off: missing movie: manager state %d (the model expects a hang in 1)",
              r.manager);
        for (const char* name : {"empty.mp4", "oneframe.mp4"}) {
            r = Manager(base + name, true, false, 2500);
            CHECK(!r.done && r.manager == 5 && r.movie_state == 0,
                  "off: %s: manager state %d, uMovie %d (the model expects a hang in 5 with uMovie idle)", name,
                  r.manager, r.movie_state);
        }
    }
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
