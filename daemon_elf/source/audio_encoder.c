#include "audio_encoder.h"
#include <stdlib.h>
#include <string.h>

#define AAC_FRAMES 1024u
#define AAC_BYTES 1536u
#define MAX_PENDING 16u

struct AudioEncoder {
    AacApi api;
    int32_t id;
    uint32_t fill;
    uint64_t input_frames;
    uint64_t submitted;
    uint64_t emitted;
    uint64_t pts[MAX_PENDING];
    uint64_t last_pts;
    int16_t pcm[AAC_FRAMES * 2];
    uint8_t packet[AAC_BYTES];
};

/* Require one MPEG-4 ADTS raw_data_block with a verifiable LC stereo header.
 * The Matroska packet omits the transport header and optional CRC. */
static int adts_header(const uint8_t *p, uint32_t size) {
    if (size < 8 || size > AAC_BYTES || p[0] != 0xff || (p[1] & 0xfe) != 0xf0 ||
        (p[2] & 0xfd) != 0x4c || (p[3] >> 6) != 2 || (p[6] & 3)) return -1;
    uint32_t length = ((p[3] & 3u) << 11) | (p[4] << 3) | (p[5] >> 5);
    int header = (p[1] & 1) ? 7 : 9;
    return length == size && size > (unsigned)header ? header : -1;
}

static int release_instance(AudioEncoder *e) {
    if (e->id < 0) return 0;
    int32_t detail = 0;
    int rc = e->api.destroy(e->id, &detail);
    e->id = -1;
    return rc || detail ? -1 : 0;
}

int audio_encoder_close(AudioEncoder *e) {
    if (!e) return 0;
    int rc = release_instance(e);
    if (aac_unbind(&e->api)) rc = -1;
    free(e);
    return rc;
}

/* Test the two accepted low mode values with silence in a disposable instance.
 * Never label an unrecognized raw stream as AAC-LC. */
static int select_transport(AudioEncoder *e, unsigned bitrate) {
    for (int mode = 0; mode <= 1; ++mode) {
        int32_t detail = 0;
        e->id = e->api.create(2, 48000, bitrate, 0, mode, &detail);
        if (e->id < 0) continue;
        uint32_t length = 0;
        int rc = 0;
        for (unsigned n = 0; n < MAX_PENDING && !length && !detail && !rc; ++n)
            rc = e->api.encode(e->id, e->pcm, sizeof(e->pcm), e->packet, &length, &detail);
        if (release_instance(e)) return -1;
        if (!rc && !detail && adts_header(e->packet, length) > 0) return mode;
    }
    return -1;
}

const char *audio_encoder_open(AudioEncoder **encoder, const RecorderConfig *cfg, MkvAudioConfig *track) {
    *encoder = NULL;
    const char *error = recorder_config_check(cfg);
    if (error) return error;
    *track = (MkvAudioConfig){ .enabled = true, .sample_rate = 48000, .channels = 2,
                               .codec = cfg->audio };
    if (cfg->audio == MKV_AUDIO_LPCM) {
        track->bit_depth = 16;
        return NULL;
    }
    if (cfg->audio != MKV_AUDIO_AAC) return "Unknown audio encoder";

    AudioEncoder *e = calloc(1, sizeof(*e));
    if (!e) return "AAC buffer allocation failed";
    e->id = -1;
    error = aac_bind(&e->api);
    if (!error) {
        int mode = select_transport(e, cfg->aac_bitrate);
        if (mode < 0) error = "M4aacEnc rejected bitrate or failed 48 kHz stereo AAC-LC ADTS probe";
        else {
            int32_t detail = 0;
            e->id = e->api.create(2, 48000, cfg->aac_bitrate, 0, mode, &detail);
            if (e->id < 0 || detail) error = "M4aacEnc session creation failed";
        }
    }
    if (error) {
        audio_encoder_close(e);
        return error;
    }
    track->delay_samples = cfg->aac_delay_samples;
    *encoder = e;
    return NULL;
}

static int emit(AudioEncoder *e, MkvMuxer *m, uint32_t size, bool finishing) {
    if (!size) return 0;
    int header = adts_header(e->packet, size);
    if (header < 0 || (!finishing && e->emitted >= e->submitted)) return -1;
    uint64_t pts = e->emitted < e->submitted ? e->pts[e->emitted % MAX_PENDING] :
        e->last_pts + (e->emitted - e->submitted + 1) * AAC_FRAMES * 1000000ULL / 48000;
    uint64_t end = (e->emitted + 1) * AAC_FRAMES;
    uint64_t needed = e->input_frames + m->audio.delay_samples;
    if (end >= needed + AAC_FRAMES) return -1;
    uint32_t discard = end > needed ? (uint32_t)(end - needed) : 0;
    if (mkv_muxer_write_audio_packet(m, MKV_AUDIO_AAC, pts / 1000, e->packet + header,
                                     size - header, discard)) return -1;
    ++e->emitted;
    return 0;
}

static int submit(AudioEncoder *e, MkvMuxer *m, const int16_t *pcm) {
    uint32_t size = 0;
    int32_t detail = 0;
    if (e->api.encode(e->id, pcm, sizeof(e->pcm), e->packet, &size, &detail) || detail)
        return -1;
    e->fill = 0;
    ++e->submitted;
    return emit(e, m, size, false);
}

int audio_encoder_push(AudioEncoder *e, MkvMuxer *m, uint64_t pts_us,
                       const int16_t *stereo, uint32_t frames) {
    if (!frames || !stereo || frames > 1024) return -1;
    if (!e) return mkv_muxer_write_audio_pcm(m, pts_us / 1000, stereo, frames * 4u);

    for (unsigned offset = 0; offset < frames; ) {
        if (!e->fill) {
            if (e->submitted - e->emitted >= MAX_PENDING) return -1;
            e->last_pts = pts_us + offset * 1000000ULL / 48000;
            e->pts[e->submitted % MAX_PENDING] = e->last_pts;
            /* The synchronous encoder finishes before the daemon releases this slot. */
            if (frames - offset == AAC_FRAMES && ((uintptr_t)stereo & 15u) == 0) {
                e->input_frames += AAC_FRAMES;
                return submit(e, m, stereo);
            }
        }
        unsigned take = AAC_FRAMES - e->fill;
        if (take > frames - offset) take = frames - offset;
        memcpy(e->pcm + 2 * e->fill, stereo + 2 * offset, take * 4);
        e->input_frames += take;
        e->fill += take;
        offset += take;
        if (e->fill == AAC_FRAMES && submit(e, m, e->pcm)) return -1;
    }
    return 0;
}

int audio_encoder_finish(AudioEncoder *e, MkvMuxer *m) {
    if (!e || !e->input_frames) return 0;
    if (e->fill) {
        memset(e->pcm + e->fill * 2, 0, (AAC_FRAMES - e->fill) * 4);
        if (submit(e, m, e->pcm)) return -1;
    }
    uint64_t expected = (e->input_frames + m->audio.delay_samples + AAC_FRAMES - 1) / AAC_FRAMES;
    /* No extra packets can be accepted after the declared delay and padding. */
    while (e->emitted < expected) {
        uint32_t size = 0;
        int32_t detail = 0;
        if (e->api.flush(e->id, e->packet, &size, &detail) || detail || !size ||
            emit(e, m, size, true)) return -1;
    }
    return e->emitted == expected ? 0 : -1;
}
