#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/mkv_muxer.h"

#ifdef TEST_VIDEO_PIPELINE
#include "video_encoder.h"
#include "audio_encoder.h"
#include "shm_ring.h"
#include <fcntl.h>
#include <io.h>
#include <malloc.h>
void fixture_init(FILE *encoded, FILE *input);
int check_config(void);
static uint32_t frame[720][1280];

static int check_overflow(void) {
    ShmRingBuffer *ring = _aligned_malloc(sizeof(*ring), 64);
    if (!ring) return 1;
    memset(ring, 0, sizeof(*ring));
    ring->video_write_idx = PS4REC_VIDEO_SLOTS;
    ring->audio_write_idx = PS4REC_AUDIO_SLOTS;
    const int16_t samples[2] = {0};
    bool failed = shm_video_try_acquire_write(ring) != NULL ||
                  shm_audio_push(ring, 0, 1, 2, samples) ||
                  ring->dropped_frames != 1 || ring->dropped_audio != 1;
    _aligned_free(ring);
    return failed;
}

/* Replace the temporary file's descriptor with a read-only one to force a write error. */
static int check_write_error(const char *path) {
    MkvConfig config = { .audio = { .enabled = true, .sample_rate = 48000, .channels = 2 } };
    MkvMuxer muxer;
    if (mkv_muxer_open(&muxer, path, &config)) return 1;
    int fd = _open(path, _O_RDONLY | _O_BINARY);
    if (fd < 0 || _dup2(fd, muxer.fd) != 0) return 1;
    _close(fd);
    int flush = mkv_muxer_flush(&muxer);
    int close_result = mkv_muxer_close(&muxer);
    return flush == 0 || close_result == 0;
}
#else
/* Valid Baseline Profile @ L4.0 1920x1080 (120x68 MBs, crop_bottom=8) SPS & PPS.
 * Bitstream generated for 1920x1080 Baseline, pic_order_cnt_type=2, num_ref_frames=1. */
static const uint8_t kSynthSPS[] = {
    0x00, 0x00, 0x00, 0x01,
    0x67, 0x42, 0xC0, 0x28, 0xDA, 0x01, 0xE0, 0x08, 0x9F, 0x96, 0x10, 0x00,
    0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x03, 0xC8, 0xF1, 0x83, 0x19,
    0x60
};

static const uint8_t kSynthPPS[] = {
    0x00, 0x00, 0x00, 0x01,
    0x68, 0xCE, 0x3C, 0x80
};

/* Minimal synthetic IDR and P-frame NALUs (valid NALU headers + slice payload). */
static const uint8_t kSynthIDR[] = {
    0x00, 0x00, 0x00, 0x01,
    0x65, 0x88, 0x84, 0x21, 0xA0, 0x00, 0x00, 0x03, 0x00, 0x10
};

static const uint8_t kSynthP[] = {
    0x00, 0x00, 0x00, 0x01,
    0x41, 0x9A, 0x24, 0x6C, 0x40, 0x00
};

#endif

static int verify_ebml_prefix(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    uint8_t hdr[256];
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    fseek(f, 0, SEEK_END);
    long total = ftell(f);
    fclose(f);

    if (n < 64) return -1;
    /* Check EBML magic 0x1A45DFA3 */
    if (hdr[0] != 0x1A || hdr[1] != 0x45 || hdr[2] != 0xDF || hdr[3] != 0xA3) {
        fprintf(stderr, "Missing EBML header magic\n");
        return -1;
    }

    /* Search for "matroska", Segment ID 18 53 80 67 + unknown size, V_MPEG4/ISO/AVC, A_PCM/INT/LIT */
    bool has_doctype = false;
    bool has_segment = false;
    for (size_t i = 0; i + 8 <= n; i++) {
        if (memcmp(hdr + i, "matroska", 8) == 0) has_doctype = true;
        if (i + 12 <= n &&
            hdr[i] == 0x18 && hdr[i + 1] == 0x53 && hdr[i + 2] == 0x80 && hdr[i + 3] == 0x67 &&
            hdr[i + 4] == 0x01 && hdr[i + 5] == 0xFF && hdr[i + 11] == 0xFF) {
            has_segment = true;
        }
    }

    printf("Verified EBML header (%ld bytes total), doctype=%d, streamable_segment=%d\n",
           total, (int)has_doctype, (int)has_segment);
    return (has_doctype && has_segment) ? 0 : -1;
}

int main(int argc, char **argv) {
    const char *out_path = argc > 1 ? argv[1] : "test_out.mkv";

    MkvConfig cfg = {0};
    cfg.video.enabled  = true;
    cfg.video.width    = 1920;
    cfg.video.height   = 1080;
    cfg.video.fps      = 30;
#ifdef TEST_VIDEO_PIPELINE
    if (check_config() || check_overflow() || check_write_error(out_path)) {
        fprintf(stderr, "Configuration, overflow or write failure test failed\n");
        return 1;
    }
    char lpcm[] = "[audio]\r\ncodec=LPCM\r\n[video]\r\nencoder=SOFTWARE";
    char aac[] = "[audio]\ncodec=AAC\nsample_rate=48000\nchannels=2\naac_delay_samples=1024\naac_bitrate=256000";
    RecorderConfig config;
    if (recorder_config_parse(&config, argc == 4 ? aac : lpcm)) return 1;
    FILE *encoded = NULL, *input = NULL;
    if (argc == 4) {
        encoded = fopen(argv[2], "rb");
        input = fopen(argv[3], "rb");
        if (!encoded || !input) return 1;
        fixture_init(encoded, input);
    }
    AudioEncoder *audio;
    const char *error = audio_encoder_open(&audio, &config, &cfg.audio);
    if (error) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    const char *video_failure = NULL;
    VideoPipeline *vp = video_pipeline_create(1920, 1080, 30, 10000, 60, &video_failure);
    if (!vp) {
        fprintf(stderr, "Video pipeline initialization failed at %s\n", video_failure);
        return 1;
    }
    video_pipeline_get_headers(vp, &cfg.video.sps, &cfg.video.sps_size,
                               &cfg.video.pps, &cfg.video.pps_size);
#else
    cfg.video.sps      = kSynthSPS;
    cfg.video.sps_size = sizeof(kSynthSPS);
    cfg.video.pps      = kSynthPPS;
    cfg.video.pps_size = sizeof(kSynthPPS);
    cfg.audio.enabled     = true;
    cfg.audio.sample_rate = 48000;
    cfg.audio.channels    = 2;
    cfg.audio.bit_depth   = 16;
#endif

    MkvMuxer muxer;
    if (mkv_muxer_open(&muxer, out_path, &cfg) != 0) {
        fprintf(stderr, "mkv_muxer_open failed\n");
        return 1;
    }
    MkvMuxer duplicate;
    cfg.exclusive_create = true;
    if (mkv_muxer_open(&duplicate, out_path, &cfg) != MKV_FILE_EXISTS) {
        fprintf(stderr, "Existing capture was not protected\n");
        return 1;
    }
    const uint8_t wrong_packet[4] = {0};
    if ((cfg.audio.codec == MKV_AUDIO_LPCM &&
         mkv_muxer_write_audio_packet(&muxer, MKV_AUDIO_AAC, 0, wrong_packet, 4, 0) == 0) ||
        (cfg.audio.codec == MKV_AUDIO_AAC &&
         mkv_muxer_write_audio_pcm(&muxer, 0, wrong_packet, 4) == 0)) {
        fprintf(stderr, "Muxer accepted an audio packet of the wrong type\n");
        return 1;
    }

    /* Mux 4 seconds @ 30fps (120 video frames, IDR every 60 frames) interleaved with 48kHz stereo PCM (512-frame grains) */
    const uint32_t total_video_frames = 120;
    const uint32_t audio_grain = 512;
    int16_t pcm[512 * 2];
    uint64_t audio_samples_written = 0;
    uint32_t video_idx = 0;

    const double two_pi = 6.28318530717958647692;
    while (video_idx < total_video_frames || audio_samples_written < 192000) {
        int64_t v_pts_ms = ((int64_t)video_idx * 1000) / 30;
        int64_t a_pts_ms = (int64_t)((audio_samples_written * 1000ULL) / 48000ULL);

        if (video_idx == total_video_frames || a_pts_ms <= v_pts_ms) {
            for (uint32_t i = 0; i < audio_grain; i++) {
                double t = (double)(audio_samples_written + i) / 48000.0;
                int16_t l = (int16_t)(12000.0 * sin(two_pi * 440.0 * t));
                int16_t r = (int16_t)(12000.0 * sin(two_pi * 554.37 * t));
                pcm[i * 2 + 0] = l;
                pcm[i * 2 + 1] = r;
            }
#ifdef TEST_VIDEO_PIPELINE
            int rc = audio_encoder_push(audio, &muxer, audio_samples_written * 1000000ULL / 48000,
                                        pcm, audio_grain);
#else
            int rc = mkv_muxer_write_audio_pcm(&muxer, a_pts_ms, pcm, sizeof(pcm));
#endif
            if (rc != 0) {
                fprintf(stderr, "audio submission failed\n");
                return 1;
            }
            audio_samples_written += audio_grain;
        } else {
#ifdef TEST_VIDEO_PIPELINE
            bool is_idr;
            const uint8_t *nal;
            size_t nal_sz;
            memset(frame[video_idx * 6], 0xff, 6 * sizeof(frame[0]));
            if (video_pipeline_encode_frame(vp, (const uint8_t *)frame, sizeof(frame),
                                            1280, 720, 1280, 1, 0, false,
                                            &nal, &nal_sz, &is_idr) != 0 ||
                is_idr != (video_idx % 60 == 0)) {
                fprintf(stderr, "Encoding failed at frame %u\n", video_idx);
                return 1;
            }
#else
            bool is_idr = (video_idx % 60) == 0;
            const uint8_t *nal = is_idr ? kSynthIDR : kSynthP;
            size_t nal_sz = is_idr ? sizeof(kSynthIDR) : sizeof(kSynthP);
#endif
            if (mkv_muxer_write_video_annexb(&muxer, v_pts_ms, is_idr, nal, nal_sz) != 0) {
                fprintf(stderr, "mkv_muxer_write_video_annexb failed\n");
                return 1;
            }
            video_idx++;
        }
    }

#ifdef TEST_VIDEO_PIPELINE
    if (audio_encoder_finish(audio, &muxer) || audio_encoder_close(audio)) {
        fprintf(stderr, "Audio flush or cleanup failed\n");
        return 1;
    }
    if (encoded) fclose(encoded);
    if (input) fclose(input);
    video_pipeline_destroy(vp);
#endif
    if (mkv_muxer_close(&muxer) != 0) {
        fprintf(stderr, "mkv_muxer_close failed\n");
        return 1;
    }

    if (verify_ebml_prefix(out_path) != 0) {
        fprintf(stderr, "verify_ebml_prefix failed\n");
        return 1;
    }

    printf("Muxed 120 video frames + %llu audio samples to %s\n",
           (unsigned long long)audio_samples_written, out_path);
    return 0;
}
