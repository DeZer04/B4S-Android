/* B4S-Android (GPL-2.0-or-later): the NDK media API (AMediaCodec, AMediaExtractor, AMediaFormat, AMediaDataSource)
 * as far as runtime/gpu/compat/avplayer_android.cpp uses it, declared for a Linux PC test (tools/app/movietest).
 * Signatures as in the NDK's media/Ndk*.h; the test defines the functions (movie_skip_test.cpp). */
#ifndef B4S_FAKE_NDK_MEDIA_H
#define B4S_FAKE_NDK_MEDIA_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AMEDIA_OK = 0,
    AMEDIACODEC_ERROR_INSUFFICIENT_RESOURCE = 1100,
    AMEDIACODEC_ERROR_RECLAIMED = 1101,
    AMEDIA_ERROR_UNKNOWN = -10000,
    AMEDIA_ERROR_UNSUPPORTED = -10003
} media_status_t;
typedef struct AMediaCodec AMediaCodec;
typedef struct AMediaExtractor AMediaExtractor;
typedef struct AMediaFormat AMediaFormat;
typedef struct AMediaDataSource AMediaDataSource;
typedef struct ANativeWindow ANativeWindow;
typedef struct AMediaCrypto AMediaCrypto;
typedef struct AMediaCodecBufferInfo {
    int32_t offset;
    int32_t size;
    int64_t presentationTimeUs;
    uint32_t flags;
} AMediaCodecBufferInfo;
static const int AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM = 4;
static const int AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED = -3;
static const int AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED = -2;
static const int AMEDIACODEC_INFO_TRY_AGAIN_LATER = -1;
typedef enum {
    AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC,
    AMEDIAEXTRACTOR_SEEK_NEXT_SYNC,
    AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC
} SeekMode;

typedef ssize_t (*AMediaDataSourceReadAt)(void* userdata, off64_t offset, void* buffer, size_t size);
typedef ssize_t (*AMediaDataSourceGetSize)(void* userdata);
typedef void (*AMediaDataSourceClose)(void* userdata);

extern const char* AMEDIAFORMAT_KEY_CHANNEL_COUNT;
extern const char* AMEDIAFORMAT_KEY_CHANNEL_MASK;
extern const char* AMEDIAFORMAT_KEY_COLOR_FORMAT;
extern const char* AMEDIAFORMAT_KEY_DISPLAY_CROP;
extern const char* AMEDIAFORMAT_KEY_DURATION;
extern const char* AMEDIAFORMAT_KEY_HEIGHT;
extern const char* AMEDIAFORMAT_KEY_LANGUAGE;
extern const char* AMEDIAFORMAT_KEY_MIME;
extern const char* AMEDIAFORMAT_KEY_PCM_ENCODING;
extern const char* AMEDIAFORMAT_KEY_SAMPLE_RATE;
extern const char* AMEDIAFORMAT_KEY_STRIDE;
extern const char* AMEDIAFORMAT_KEY_WIDTH;

AMediaCodec* AMediaCodec_createDecoderByType(const char* mime_type);
AMediaCodec* AMediaCodec_createCodecByName(const char* name);
media_status_t AMediaCodec_getName(AMediaCodec*, char** out_name);
void AMediaCodec_releaseName(AMediaCodec*, char* name);
media_status_t AMediaCodec_configure(AMediaCodec*, const AMediaFormat* format, ANativeWindow* surface,
                                     AMediaCrypto* crypto, uint32_t flags);
media_status_t AMediaCodec_start(AMediaCodec*);
media_status_t AMediaCodec_stop(AMediaCodec*);
media_status_t AMediaCodec_delete(AMediaCodec*);
media_status_t AMediaCodec_flush(AMediaCodec*);
uint8_t* AMediaCodec_getInputBuffer(AMediaCodec*, size_t idx, size_t* out_size);
uint8_t* AMediaCodec_getOutputBuffer(AMediaCodec*, size_t idx, size_t* out_size);
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec*, int64_t timeoutUs);
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec*, size_t idx, off_t offset, size_t size, uint64_t time,
                                            uint32_t flags);
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec*, AMediaCodecBufferInfo* info, int64_t timeoutUs);
AMediaFormat* AMediaCodec_getOutputFormat(AMediaCodec*);
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec*, size_t idx, bool render);

AMediaDataSource* AMediaDataSource_new(void);
void AMediaDataSource_delete(AMediaDataSource*);
void AMediaDataSource_setUserdata(AMediaDataSource*, void* userdata);
void AMediaDataSource_setReadAt(AMediaDataSource*, AMediaDataSourceReadAt);
void AMediaDataSource_setGetSize(AMediaDataSource*, AMediaDataSourceGetSize);
void AMediaDataSource_setClose(AMediaDataSource*, AMediaDataSourceClose);

AMediaExtractor* AMediaExtractor_new(void);
media_status_t AMediaExtractor_delete(AMediaExtractor*);
media_status_t AMediaExtractor_setDataSourceFd(AMediaExtractor*, int fd, off64_t offset, off64_t length);
media_status_t AMediaExtractor_setDataSourceCustom(AMediaExtractor*, AMediaDataSource* src);
size_t AMediaExtractor_getTrackCount(AMediaExtractor*);
AMediaFormat* AMediaExtractor_getTrackFormat(AMediaExtractor*, size_t idx);
media_status_t AMediaExtractor_selectTrack(AMediaExtractor*, size_t idx);
ssize_t AMediaExtractor_readSampleData(AMediaExtractor*, uint8_t* buffer, size_t capacity);
int AMediaExtractor_getSampleTrackIndex(AMediaExtractor*);
int64_t AMediaExtractor_getSampleTime(AMediaExtractor*);
bool AMediaExtractor_advance(AMediaExtractor*);
media_status_t AMediaExtractor_seekTo(AMediaExtractor*, int64_t seekPosUs, SeekMode mode);
ssize_t AMediaExtractor_getSampleSize(AMediaExtractor*);

media_status_t AMediaFormat_delete(AMediaFormat*);
bool AMediaFormat_getInt32(AMediaFormat*, const char* name, int32_t* out);
bool AMediaFormat_getInt64(AMediaFormat*, const char* name, int64_t* out);
bool AMediaFormat_getBuffer(AMediaFormat*, const char* name, void** data, size_t* size);
bool AMediaFormat_getString(AMediaFormat*, const char* name, const char** out);
bool AMediaFormat_getRect(AMediaFormat*, const char* name, int32_t* left, int32_t* top, int32_t* right,
                          int32_t* bottom);
void AMediaFormat_setInt32(AMediaFormat*, const char* name, int32_t value);

#ifdef __cplusplus
}
#endif
#endif
