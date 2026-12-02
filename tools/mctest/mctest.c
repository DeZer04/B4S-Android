// mctest: can the phone's hardware decoder (NDK MediaCodec) decode the game's movies from an adb
// shell process, and in what output layout? Decodes the video track of an mp4 in ByteBuffer mode
// (no surface) and prints the output format and the decode speed.
//   usage (adb shell): mctest <file.mp4> [frames=300]
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void print_format(const char* what, AMediaFormat* format) {
    const char* s = AMediaFormat_toString(format);
    printf("%s: %s\n", what, s ? s : "?");
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: mctest <file.mp4> [frames]\n");
        return 2;
    }
    const int max_frames = argc > 2 ? atoi(argv[2]) : 300;
    int fd = open(argv[1], O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) {
        perror("open");
        return 1;
    }
    AMediaExtractor* ex = AMediaExtractor_new();
    media_status_t rc = AMediaExtractor_setDataSourceFd(ex, fd, 0, st.st_size);
    if (rc != AMEDIA_OK) {
        printf("setDataSourceFd failed: %d\n", rc);
        return 1;
    }
    const size_t tracks = AMediaExtractor_getTrackCount(ex);
    int video = -1;
    const char* video_mime = NULL;
    for (size_t i = 0; i < tracks; ++i) {
        AMediaFormat* f = AMediaExtractor_getTrackFormat(ex, i);
        const char* mime = NULL;
        AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime);
        printf("track %zu: ", i);
        print_format("format", f);
        if (video < 0 && mime && !strncmp(mime, "video/", 6)) {
            video = (int)i;
            video_mime = strdup(mime);
        }
        AMediaFormat_delete(f);
    }
    if (video < 0) {
        printf("no video track\n");
        return 1;
    }
    AMediaExtractor_selectTrack(ex, video);
    AMediaFormat* vf = AMediaExtractor_getTrackFormat(ex, video);
    AMediaCodec* codec = AMediaCodec_createDecoderByType(video_mime);
    if (!codec) {
        printf("no decoder for %s\n", video_mime);
        return 1;
    }
    char* name = NULL;
    if (AMediaCodec_getName(codec, &name) == AMEDIA_OK) {
        printf("decoder: %s\n", name);
        AMediaCodec_releaseName(codec, name);
    }
    // Ask for flexible YUV 420 (COLOR_FormatYUV420Flexible = 0x7F420888).
    AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_FORMAT, 0x7F420888);
    rc = AMediaCodec_configure(codec, vf, NULL, NULL, 0);
    if (rc != AMEDIA_OK) {
        printf("configure failed: %d\n", rc);
        return 1;
    }
    AMediaCodec_start(codec);
    int in_eos = 0, frames = 0;
    double t0 = now(), first = 0;
    int64_t last_pts = -1;
    while (frames < max_frames) {
        if (!in_eos) {
            ssize_t in = AMediaCodec_dequeueInputBuffer(codec, 2000);
            if (in >= 0) {
                size_t cap;
                uint8_t* buf = AMediaCodec_getInputBuffer(codec, in, &cap);
                ssize_t n = AMediaExtractor_readSampleData(ex, buf, cap);
                if (n < 0) {
                    AMediaCodec_queueInputBuffer(codec, in, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    in_eos = 1;
                } else {
                    AMediaCodec_queueInputBuffer(codec, in, 0, n, AMediaExtractor_getSampleTime(ex), 0);
                    AMediaExtractor_advance(ex);
                }
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t out = AMediaCodec_dequeueOutputBuffer(codec, &info, 2000);
        if (out >= 0) {
            if (!frames) {
                first = now() - t0;
                size_t size;
                uint8_t* data = AMediaCodec_getOutputBuffer(codec, out, &size);
                printf("first frame after %.1f ms: %d bytes at offset %d (buffer %zu), pts %lld, data %p\n", first * 1e3,
                       info.size, info.offset, size, (long long)info.presentationTimeUs, (void*)data);
            }
            last_pts = info.presentationTimeUs;
            AMediaCodec_releaseOutputBuffer(codec, out, false);
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
            ++frames;
        } else if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* of = AMediaCodec_getOutputFormat(codec);
            print_format("output format", of);
            AMediaFormat_delete(of);
        }
    }
    const double dt = now() - t0;
    printf("%d frames in %.2f s: %.1f fps (last pts %.2f s)\n", frames, dt, frames / dt, last_pts / 1e6);
    AMediaCodec_stop(codec);
    AMediaCodec_delete(codec);
    AMediaExtractor_delete(ex);
    return 0;
}
