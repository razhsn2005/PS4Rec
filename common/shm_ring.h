#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS4REC_SHM_NAME          "/ps4_usb_rec_shm"
#define PS4REC_SHM_FILE          "/data/ps4_usb_rec_shm.bin"
#define PS4REC_SHM_MAGIC         0x50533452u /* "PS4R" */
#define PS4REC_SHM_VERSION       1u

#define PS4REC_STATE_IDLE        0u
#define PS4REC_STATE_RECORDING   1u
#define PS4REC_STATE_STOPPING    2u

#define PS4REC_VIDEO_SLOTS       3u
#define PS4REC_VIDEO_MAX_WIDTH   1920u
#define PS4REC_VIDEO_MAX_HEIGHT  1152u /* Accommodates 1080 linear, 1088 base tiled, 1152 Neo tiled */
#define PS4REC_VIDEO_SLOT_BYTES  (PS4REC_VIDEO_MAX_WIDTH * PS4REC_VIDEO_MAX_HEIGHT * 4u)

#define PS4REC_AUDIO_SLOTS       256u
#define PS4REC_AUDIO_MAX_SAMPLES 2048u /* 1024 stereo S16 frames = 4096 bytes */

typedef struct __attribute__((aligned(64))) ShmVideoSlot {
    uint64_t pts_us;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t tiling_mode;  /* 0 = tiled, 1 = linear */
    uint32_t pixel_format;
    uint32_t data_bytes;
    uint8_t  frame_data[PS4REC_VIDEO_SLOT_BYTES];
} ShmVideoSlot;

typedef struct __attribute__((aligned(64))) ShmAudioSlot {
    uint64_t pts_us;
    uint32_t num_frames;   /* stereo frames (num_frames * channels <= PS4REC_AUDIO_MAX_SAMPLES) */
    uint16_t channels;
    uint16_t reserved;
    int16_t  pcm[PS4REC_AUDIO_MAX_SAMPLES];
} ShmAudioSlot;

typedef struct __attribute__((aligned(64))) ShmRingBuffer {
    uint32_t magic;
    uint32_t version;
    volatile uint32_t state;
    uint32_t is_neo_mode;
    uint64_t t0_us;
    volatile uint64_t dropped_frames;
    volatile uint64_t dropped_audio;

    __attribute__((aligned(64))) volatile uint32_t video_write_idx;
    __attribute__((aligned(64))) volatile uint32_t video_read_idx;
    __attribute__((aligned(64))) volatile uint32_t audio_write_idx;
    __attribute__((aligned(64))) volatile uint32_t audio_read_idx;

    ShmVideoSlot video_slots[PS4REC_VIDEO_SLOTS];
    ShmAudioSlot audio_slots[PS4REC_AUDIO_SLOTS];
} ShmRingBuffer;

static inline bool shm_ring_is_active(const ShmRingBuffer *shm) {
    if (!shm) return false;
    uint32_t magic = __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE);
    if (magic != PS4REC_SHM_MAGIC) return false;
    uint32_t state = __atomic_load_n(&shm->state, __ATOMIC_ACQUIRE);
    return state == PS4REC_STATE_RECORDING;
}

static inline ShmVideoSlot *shm_video_try_acquire_write(ShmRingBuffer *shm) {
    uint32_t w = __atomic_load_n(&shm->video_write_idx, __ATOMIC_RELAXED);
    uint32_t r = __atomic_load_n(&shm->video_read_idx, __ATOMIC_ACQUIRE);
    if ((uint32_t)(w - r) >= PS4REC_VIDEO_SLOTS) {
        __atomic_fetch_add(&shm->dropped_frames, 1ULL, __ATOMIC_RELAXED);
        return NULL;
    }
    return &shm->video_slots[w % PS4REC_VIDEO_SLOTS];
}

static inline void shm_video_commit_write(ShmRingBuffer *shm) {
    uint32_t w = __atomic_load_n(&shm->video_write_idx, __ATOMIC_RELAXED);
    __atomic_store_n(&shm->video_write_idx, w + 1u, __ATOMIC_RELEASE);
}

static inline const ShmVideoSlot *shm_video_try_peek_read(const ShmRingBuffer *shm) {
    uint32_t r = __atomic_load_n(&shm->video_read_idx, __ATOMIC_RELAXED);
    uint32_t w = __atomic_load_n(&shm->video_write_idx, __ATOMIC_ACQUIRE);
    if (r == w) return NULL;
    return &shm->video_slots[r % PS4REC_VIDEO_SLOTS];
}

static inline void shm_video_release_read(ShmRingBuffer *shm) {
    uint32_t r = __atomic_load_n(&shm->video_read_idx, __ATOMIC_RELAXED);
    __atomic_store_n(&shm->video_read_idx, r + 1u, __ATOMIC_RELEASE);
}

static inline bool shm_audio_push(ShmRingBuffer *shm, uint64_t pts_us,
                                  uint32_t num_frames, uint16_t channels,
                                  const int16_t *pcm) {
    if (!shm || !pcm || num_frames == 0 || (uint32_t)num_frames * channels > PS4REC_AUDIO_MAX_SAMPLES) {
        return false;
    }
    uint32_t w = __atomic_load_n(&shm->audio_write_idx, __ATOMIC_RELAXED);
    uint32_t r = __atomic_load_n(&shm->audio_read_idx, __ATOMIC_ACQUIRE);
    if ((uint32_t)(w - r) >= PS4REC_AUDIO_SLOTS) {
        __atomic_fetch_add(&shm->dropped_audio, 1ULL, __ATOMIC_RELAXED);
        return false;
    }
    ShmAudioSlot *slot = &shm->audio_slots[w % PS4REC_AUDIO_SLOTS];
    slot->pts_us     = pts_us;
    slot->num_frames = num_frames;
    slot->channels   = channels;
    slot->reserved   = 0;
    size_t bytes     = (size_t)num_frames * channels * sizeof(int16_t);
    for (size_t i = 0; i < (bytes / sizeof(int16_t)); i++) {
        slot->pcm[i] = pcm[i];
    }
    __atomic_store_n(&shm->audio_write_idx, w + 1u, __ATOMIC_RELEASE);
    return true;
}

static inline const ShmAudioSlot *shm_audio_try_peek_read(const ShmRingBuffer *shm) {
    uint32_t r = __atomic_load_n(&shm->audio_read_idx, __ATOMIC_RELAXED);
    uint32_t w = __atomic_load_n(&shm->audio_write_idx, __ATOMIC_ACQUIRE);
    if (r == w) return NULL;
    return &shm->audio_slots[r % PS4REC_AUDIO_SLOTS];
}

static inline void shm_audio_release_read(ShmRingBuffer *shm) {
    uint32_t r = __atomic_load_n(&shm->audio_read_idx, __ATOMIC_RELAXED);
    __atomic_store_n(&shm->audio_read_idx, r + 1u, __ATOMIC_RELEASE);
}

#ifdef __cplusplus
}
#endif
