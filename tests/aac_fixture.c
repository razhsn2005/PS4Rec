/* Windows test double. Replay FFmpeg ADTS for the matching PCM, withholding
 * the first output until the next submit to exercise delayed packet delivery. */
#include "audio_encoder.h"
#include <stdio.h>
#include <string.h>

static FILE *adts;
static FILE *pcm;
static unsigned submitted;
static unsigned flushed;
static bool probing;
static bool active;

void fixture_init(FILE *encoded, FILE *input) {
    adts = encoded;
    pcm = input;
    probing = true;
}

static int32_t create(int32_t channels, int32_t hz, int32_t bitrate, int32_t format,
                      int32_t mode, int32_t *detail) {
    *detail = 0;
    if (active || channels != 2 || hz != 48000 || bitrate != 256000 || format || mode != 1)
        return -1;
    active = true;
    rewind(adts);
    return 17;
}

static int packet(uint8_t *out, uint32_t *size) {
    if (fread(out, 1, 7, adts) != 7) return -1;
    *size = ((out[3] & 3u) << 11) | (out[4] << 3) | (out[5] >> 5);
    if (*size < 8 || *size > 1536) return -1;
    return fread(out + 7, 1, *size - 7, adts) == *size - 7 ? 0 : -1;
}

static int32_t encode(int32_t id, const int16_t *input, uint32_t bytes,
                      uint8_t *out, uint32_t *size, int32_t *detail) {
    *detail = 0;
    if (!active || id != 17 || bytes != 4096) return -1;
    if (probing) return packet(out, size);
    uint8_t expected[4096] = {0};
    if (!fread(expected, 1, sizeof(expected), pcm) || memcmp(input, expected, bytes)) return -1;
    if (++submitted == 1) {
        *size = 0;
        return 0;
    }
    return packet(out, size);
}

static int32_t flush(int32_t id, uint8_t *out, uint32_t *size, int32_t *detail) {
    *detail = 0;
    if (!active || id != 17 || probing) return -1;
    ++flushed;
    return packet(out, size);
}

static int32_t destroy(int32_t id, int32_t *detail) {
    *detail = 0;
    if (!active || id != 17) return -1;
    active = false;
    probing = false;
    return 0;
}

const char *aac_bind(AacApi *api) {
    if (!adts || !pcm) return "Unexpected AAC initialization in LPCM mode";
    *api = (AacApi){ .create = create, .encode = encode, .flush = flush, .destroy = destroy };
    return NULL;
}

int aac_unbind(AacApi *api) {
    (void)api;
    return active || submitted != 188 || flushed != 2 || fgetc(adts) != EOF || fgetc(pcm) != EOF;
}

int check_config(void) {
    char invalid[][100] = {
        "[audio]\ncodec=MP3", "[audio]\nchannels=1", "[audio]\nsample_rate=44100",
        "[audio]\ncodec=AAC\ncodec=LPCM", "[audio]\naac_bitrate=320001",
        "[audio]\naac_bitrate=123xyz", "[audio]\ncodec=AAC", "[video]\nencoder=VCE",
        "[video]\nencoder=AUTO", "[audio]\ncodec=AAC\naac_delay_samples=-1"
    };
    RecorderConfig cfg;
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        if (!recorder_config_parse(&cfg, invalid[i]) && !recorder_config_check(&cfg)) return 1;
    }
    char empty[] = "";
    return recorder_config_parse(&cfg, empty) || cfg.audio != MKV_AUDIO_LPCM ||
           cfg.video != VIDEO_SOFTWARE;
}
