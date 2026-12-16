#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MKV_WRITE_BUF_SIZE (512u * 1024u)
#define MKV_CLUSTER_INTERVAL_MS 2000
enum {
    MKV_OPEN_CONFIG = -1,
    MKV_FILE_EXISTS = -2,
    MKV_OPEN_BUFFER = -3,
    MKV_OPEN_FILE = -4,
    MKV_OPEN_HEADERS = -5
};

typedef struct MkvVideoConfig {
    bool           enabled;
    uint32_t       width;
    uint32_t       height;
    uint32_t       fps;
    const uint8_t *sps;      /* Raw SPS NALU (with or without Annex-B start code) */
    size_t         sps_size;
    const uint8_t *pps;      /* Raw PPS NALU (with or without Annex-B start code) */
    size_t         pps_size;
} MkvVideoConfig;

typedef enum { MKV_AUDIO_LPCM, MKV_AUDIO_AAC } MkvAudioCodec;

typedef struct MkvAudioConfig {
    bool     enabled;
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bit_depth;
    MkvAudioCodec codec;
    uint32_t delay_samples;
} MkvAudioConfig;

typedef struct MkvConfig {
    MkvVideoConfig video;
    MkvAudioConfig audio;
    bool exclusive_create;
} MkvConfig;

typedef struct MkvMuxer {
    int32_t  fd;
    int32_t  open_error; /* sceKernelOpen result on PS4, errno on host */
    uint8_t *buf;
    size_t   buf_pos;
    uint64_t bytes_written;

    bool     video_enabled;
    bool     audio_enabled;
    uint8_t  video_track_num;
    uint8_t  audio_track_num;
    MkvAudioConfig audio;
    uint64_t audio_packets;
    double video_frame_ms;
    double duration_ms;
    uint64_t duration_offset;
    uint64_t segment_offset;
    uint64_t cluster_offset;
    struct MkvCue *cues;
    size_t cue_count;
    size_t cue_cap;

    bool     header_written;
    bool     write_failed;
    bool     cluster_open;
    int64_t  cluster_pts_ms;

    uint8_t *avcc_scratch;
    size_t   avcc_scratch_cap;
} MkvMuxer;

/* Opens output path, allocates 512 KB write buffer, and writes EBML + Segment + Tracks headers.
 * Returns 0 on success, MKV_FILE_EXISTS or MKV_OPEN_* on error. */
int mkv_muxer_open(MkvMuxer *m, const char *path, const MkvConfig *cfg);

/* Writes an Annex-B (or single raw NALU if no start code) H.264 frame to Track 1.
 * Automatically converts Annex-B start codes to 4-byte AVCC lengths and opens a new
 * Cluster every >= 2000 ms on keyframes (or >= 30000 ms safety fallback). */
int mkv_muxer_write_video_annexb(MkvMuxer *m, int64_t pts_ms, bool is_keyframe,
                                 const uint8_t *data, size_t size);

/* Writes raw little-endian S16 interleaved PCM samples to the audio track. */
int mkv_muxer_write_audio_pcm(MkvMuxer *m, int64_t pts_ms,
                              const void *pcm, size_t size_bytes);

/* One raw AAC-LC access unit, without an ADTS header. */
int mkv_muxer_write_audio_packet(MkvMuxer *m, MkvAudioCodec codec, int64_t pts_ms,
                                const uint8_t *data, size_t size, uint32_t discard_samples);

/* Flushes userspace write buffer to the underlying file descriptor. */
int mkv_muxer_flush(MkvMuxer *m);

/* Flushes buffered bytes, closes the file, and frees internal buffers. */
int mkv_muxer_close(MkvMuxer *m);

#ifdef __cplusplus
}
#endif
