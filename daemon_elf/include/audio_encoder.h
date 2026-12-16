#pragma once

#include "recorder_config.h"

typedef struct AudioEncoder AudioEncoder;

/* Output timestamps are relative to the same capture epoch as the video. */
const char *audio_encoder_open(AudioEncoder **encoder, const RecorderConfig *cfg, MkvAudioConfig *track);
int audio_encoder_push(AudioEncoder *encoder, MkvMuxer *muxer, uint64_t pts_us,
                       const int16_t *stereo, uint32_t frames);
int audio_encoder_finish(AudioEncoder *encoder, MkvMuxer *muxer);
int audio_encoder_close(AudioEncoder *encoder);

/* Call layout observed in the specific M4aacEnc ELF documented in docs/Native-encoders.md. */
typedef struct {
    int32_t (*create)(int32_t channels, int32_t hz, int32_t bitrate, int32_t format,
                      int32_t mode, int32_t *detail);
    int32_t (*encode)(int32_t id, const int16_t *pcm, uint32_t bytes,
                      uint8_t *out, uint32_t *size, int32_t *detail);
    int32_t (*flush)(int32_t id, uint8_t *out, uint32_t *size, int32_t *detail);
    int32_t (*destroy)(int32_t id, int32_t *detail);
    bool loaded_here;
} AacApi;

const char *aac_bind(AacApi *api);
int aac_unbind(AacApi *api);
