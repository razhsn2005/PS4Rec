#pragma once

#include "mkv_muxer.h"

typedef enum { VIDEO_SOFTWARE, VIDEO_VCE } VideoBackend;

typedef struct {
    MkvAudioCodec audio;
    VideoBackend video;
    unsigned aac_bitrate;
    int aac_delay_samples;
} RecorderConfig;

/* Parses a writable, NUL-terminated INI buffer. NULL means success. */
const char *recorder_config_parse(RecorderConfig *cfg, char *text);
const char *recorder_config_check(const RecorderConfig *cfg);
