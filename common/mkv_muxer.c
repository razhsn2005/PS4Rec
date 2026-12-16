#include "mkv_muxer.h"

#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>

#if defined(__PS4__) || defined(__ORBIS__)
#include <fcntl.h>
#include <orbis/libkernel.h>
#include <orbis/_types/errors.h>
#elif defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

static int platform_open_write(const char *path, bool exclusive, int32_t *error) {
#if defined(__PS4__) || defined(__ORBIS__)
    int fd = sceKernelOpen(path, O_WRONLY | O_CREAT | (exclusive ? O_EXCL : O_TRUNC), 0777);
    if (fd < 0) *error = fd;
    if ((uint32_t)fd == ORBIS_KERNEL_ERROR_EEXIST) return MKV_FILE_EXISTS;
#else
#ifdef _WIN32
    int fd = _open(path, _O_WRONLY | _O_CREAT | _O_BINARY | (exclusive ? _O_EXCL : _O_TRUNC),
                   _S_IREAD | _S_IWRITE);
#else
    int fd = open(path, O_WRONLY | O_CREAT | (exclusive ? O_EXCL : O_TRUNC), 0644);
#endif
    if (fd < 0) *error = errno;
    if (*error == EEXIST) return MKV_FILE_EXISTS;
#endif
    return fd < 0 ? MKV_OPEN_FILE : fd;
}

static int platform_write_all(int32_t fd, const uint8_t *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#if defined(__PS4__) || defined(__ORBIS__)
        ssize_t n = (ssize_t)sceKernelWrite(fd, data + sent, len - sent);
#elif defined(_WIN32)
        unsigned int chunk = (len - sent) > 0x40000000u ? 0x40000000u : (unsigned int)(len - sent);
        int n = _write(fd, data + sent, chunk);
#else
        ssize_t n = write(fd, data + sent, len - sent);
#endif
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int platform_seek(int32_t fd, uint64_t offset) {
#if defined(__PS4__) || defined(__ORBIS__)
    return sceKernelLseek(fd, (off_t)offset, SEEK_SET) < 0 ? -1 : 0;
#elif defined(_WIN32)
    return _lseeki64(fd, offset, SEEK_SET) < 0 ? -1 : 0;
#else
    return lseek(fd, (off_t)offset, SEEK_SET) < 0 ? -1 : 0;
#endif
}

static int platform_close(int32_t fd) {
#if defined(__PS4__) || defined(__ORBIS__)
    return sceKernelClose(fd);
#elif defined(_WIN32)
    return _close(fd);
#else
    return close(fd);
#endif
}

static int buf_flush(MkvMuxer *m) {
    if (!m || m->fd < 0 || m->write_failed) return -1;
    if (m->buf_pos == 0) return 0;
    if (platform_write_all(m->fd, m->buf, m->buf_pos) != 0) {
        // A partial write cannot be safely replayed during close.
        m->write_failed = true;
        m->buf_pos = 0;
        return -1;
    }
    m->bytes_written += m->buf_pos;
    m->buf_pos = 0;
    return 0;
}

static int buf_write(MkvMuxer *m, const void *src, size_t len) {
    if (!m || m->fd < 0 || m->write_failed) return -1;
    if (len == 0) return 0;

    const uint8_t *p = (const uint8_t *)src;
    if (m->buf_pos + len <= MKV_WRITE_BUF_SIZE) {
        memcpy(m->buf + m->buf_pos, p, len);
        m->buf_pos += len;
        return 0;
    }

    if (buf_flush(m) != 0) return -1;

    if (len >= MKV_WRITE_BUF_SIZE) {
        if (platform_write_all(m->fd, p, len) != 0) {
            m->write_failed = true;
            return -1;
        }
        m->bytes_written += len;
        return 0;
    }

    memcpy(m->buf, p, len);
    m->buf_pos = len;
    return 0;
}

/* ---- EBML encoding helpers ---- */

static size_t encode_ebml_id(uint32_t id, uint8_t out[4]) {
    if (id <= 0xFFu) {
        out[0] = (uint8_t)id;
        return 1;
    } else if (id <= 0xFFFFu) {
        out[0] = (uint8_t)(id >> 8);
        out[1] = (uint8_t)(id);
        return 2;
    } else if (id <= 0xFFFFFFu) {
        out[0] = (uint8_t)(id >> 16);
        out[1] = (uint8_t)(id >> 8);
        out[2] = (uint8_t)(id);
        return 3;
    } else {
        out[0] = (uint8_t)(id >> 24);
        out[1] = (uint8_t)(id >> 16);
        out[2] = (uint8_t)(id >> 8);
        out[3] = (uint8_t)(id);
        return 4;
    }
}

static size_t encode_vint(uint64_t val, uint8_t out[8]) {
    /* VINT capacity limits (excluding all-ones reserved unknown marker) */
    uint32_t len = 1;
    if (val < ((1ULL << 7) - 1))       len = 1;
    else if (val < ((1ULL << 14) - 1)) len = 2;
    else if (val < ((1ULL << 21) - 1)) len = 3;
    else if (val < ((1ULL << 28) - 1)) len = 4;
    else if (val < ((1ULL << 35) - 1)) len = 5;
    else if (val < ((1ULL << 42) - 1)) len = 6;
    else if (val < ((1ULL << 49) - 1)) len = 7;
    else                               len = 8;

    for (uint32_t i = 0; i < len; i++) {
        out[len - 1 - i] = (uint8_t)((val >> (8u * i)) & 0xFFu);
    }
    out[0] |= (uint8_t)(1u << (8u - len));
    return len;
}

typedef struct EbmlBuf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
    bool     error;
} EbmlBuf;

static void eb_append(EbmlBuf *eb, const void *src, size_t n) {
    if (eb->error || n == 0) return;
    if (eb->len + n > eb->cap) {
        size_t new_cap = eb->cap ? eb->cap * 2 : 512;
        while (new_cap < eb->len + n) new_cap *= 2;
        uint8_t *p = (uint8_t *)realloc(eb->data, new_cap);
        if (!p) {
            eb->error = true;
            return;
        }
        eb->data = p;
        eb->cap = new_cap;
    }
    memcpy(eb->data + eb->len, src, n);
    eb->len += n;
}

static void eb_write_id(EbmlBuf *eb, uint32_t id) {
    uint8_t tmp[4];
    size_t n = encode_ebml_id(id, tmp);
    eb_append(eb, tmp, n);
}

static void eb_write_vint(EbmlBuf *eb, uint64_t val) {
    uint8_t tmp[8];
    size_t n = encode_vint(val, tmp);
    eb_append(eb, tmp, n);
}

static void eb_write_uint(EbmlBuf *eb, uint32_t id, uint64_t val) {
    uint8_t buf[8];
    uint32_t n = 1;
    uint64_t v = val;
    while ((v >>= 8) != 0) n++;
    for (uint32_t i = 0; i < n; i++) {
        buf[n - 1 - i] = (uint8_t)((val >> (8u * i)) & 0xFFu);
    }
    eb_write_id(eb, id);
    eb_write_vint(eb, n);
    eb_append(eb, buf, n);
}

static void eb_write_float64(EbmlBuf *eb, uint32_t id, double val) {
    uint64_t u = 0;
    memcpy(&u, &val, sizeof(u));
    uint8_t be[8];
    for (int i = 0; i < 8; i++) {
        be[7 - i] = (uint8_t)((u >> (8 * i)) & 0xFFu);
    }
    eb_write_id(eb, id);
    eb_write_vint(eb, 8);
    eb_append(eb, be, 8);
}

static void eb_write_bytes(EbmlBuf *eb, uint32_t id, const void *data, size_t len) {
    eb_write_id(eb, id);
    eb_write_vint(eb, len);
    eb_append(eb, data, len);
}

static void eb_write_str(EbmlBuf *eb, uint32_t id, const char *str) {
    eb_write_bytes(eb, id, str, strlen(str));
}

static void eb_write_master(EbmlBuf *eb, uint32_t id, const EbmlBuf *child) {
    if (child->error) {
        eb->error = true;
        return;
    }
    eb_write_id(eb, id);
    eb_write_vint(eb, child->len);
    eb_append(eb, child->data, child->len);
}

/* Strip optional 3-byte or 4-byte Annex-B start code from a single NALU buffer. */
static const uint8_t *strip_start_code(const uint8_t *p, size_t len, size_t *out_len) {
    if (len >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) {
        *out_len = len - 4;
        return p + 4;
    }
    if (len >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1) {
        *out_len = len - 3;
        return p + 3;
    }
    *out_len = len;
    return p;
}

static bool build_avcc_record(const MkvVideoConfig *vc, EbmlBuf *out) {
    if (!vc->sps || vc->sps_size < 4 || !vc->pps || vc->pps_size < 1) {
        return false;
    }
    size_t sps_len = 0, pps_len = 0;
    const uint8_t *sps = strip_start_code(vc->sps, vc->sps_size, &sps_len);
    const uint8_t *pps = strip_start_code(vc->pps, vc->pps_size, &pps_len);
    if (sps_len < 4 || pps_len < 1 || sps_len > 65535 || pps_len > 65535) {
        return false;
    }

    uint8_t hdr[6] = {
        0x01,   /* configurationVersion */
        sps[1], /* AVCProfileIndication */
        sps[2], /* profile_compatibility */
        sps[3], /* AVCLevelIndication */
        0xFF,   /* 6 bits reserved (1s) + lengthSizeMinusOne (3 => 4 bytes) */
        0xE1    /* 3 bits reserved (1s) + numOfSequenceParameterSets (1) */
    };
    eb_append(out, hdr, sizeof(hdr));

    uint8_t len_be[2];
    len_be[0] = (uint8_t)(sps_len >> 8);
    len_be[1] = (uint8_t)(sps_len & 0xFFu);
    eb_append(out, len_be, 2);
    eb_append(out, sps, sps_len);

    uint8_t num_pps = 1;
    eb_append(out, &num_pps, 1);
    len_be[0] = (uint8_t)(pps_len >> 8);
    len_be[1] = (uint8_t)(pps_len & 0xFFu);
    eb_append(out, len_be, 2);
    eb_append(out, pps, pps_len);
    return !out->error;
}

static int write_headers(MkvMuxer *m, const MkvConfig *cfg) {
    static const uint8_t UNKNOWN_SIZE_8[8] = {
        0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    /* 1. EBML Header */
    EbmlBuf ebml_body = {0};
    eb_write_uint(&ebml_body, 0x4286, 1);          /* EBMLVersion */
    eb_write_uint(&ebml_body, 0x42F7, 1);          /* EBMLReadVersion */
    eb_write_uint(&ebml_body, 0x42F2, 4);          /* EBMLMaxIDLength */
    eb_write_uint(&ebml_body, 0x42F3, 8);          /* EBMLMaxSizeLength */
    eb_write_str(&ebml_body,  0x4282, "matroska"); /* DocType */
    eb_write_uint(&ebml_body, 0x4287, 4);          /* DocTypeVersion */
    eb_write_uint(&ebml_body, 0x4285, 2);          /* DocTypeReadVersion */

    EbmlBuf top = {0};
    eb_write_master(&top, 0x1A45DFA3, &ebml_body);
    free(ebml_body.data);

    /* 2. Segment (unknown size for streaming safety) */
    eb_write_id(&top, 0x18538067);
    eb_append(&top, UNKNOWN_SIZE_8, 8);
    m->segment_offset = top.len;

    /* 3. Segment Info */
    EbmlBuf info = {0};
    eb_write_uint(&info, 0x2AD7B1, 1000000ULL); /* TimecodeScale = 1ms */
    eb_write_str(&info,  0x4D80,   "PS4Rec");   /* MuxingApp */
    eb_write_str(&info,  0x5741,   "PS4Rec");   /* WritingApp */
    /* Reserve the 11 bytes of a float64 Duration as Void until clean close. */
    static const uint8_t reserved[9] = {0};
    eb_write_bytes(&info, 0xEC, reserved, sizeof(reserved));
    eb_write_master(&top, 0x1549A966, &info);
    m->duration_offset = top.len - 11;
    free(info.data);

    /* 4. Tracks */
    EbmlBuf tracks = {0};

    if (cfg->video.enabled) {
        EbmlBuf avcc = {0};
        if (!build_avcc_record(&cfg->video, &avcc)) {
            free(avcc.data);
            free(tracks.data);
            free(top.data);
            return -1;
        }

        EbmlBuf vid = {0};
        eb_write_uint(&vid, 0xB0, cfg->video.width ? cfg->video.width : 1920);
        eb_write_uint(&vid, 0xBA, cfg->video.height ? cfg->video.height : 1080);

        EbmlBuf trk1 = {0};
        eb_write_uint(&trk1, 0xD7, m->video_track_num);   /* TrackNumber */
        eb_write_uint(&trk1, 0x73C5, m->video_track_num); /* TrackUID */
        eb_write_uint(&trk1, 0x83, 1);                    /* TrackType = Video */
        eb_write_uint(&trk1, 0x9C, 0);                    /* FlagLacing = 0 */
        if (cfg->video.fps > 0) {
            eb_write_uint(&trk1, 0x23E383, 1000000000ULL / cfg->video.fps);
        }
        eb_write_str(&trk1, 0x86, "V_MPEG4/ISO/AVC");
        eb_write_bytes(&trk1, 0x63A2, avcc.data, avcc.len);
        eb_write_master(&trk1, 0xE0, &vid);
        eb_write_master(&tracks, 0xAE, &trk1);

        free(avcc.data);
        free(vid.data);
        free(trk1.data);
    }

    if (cfg->audio.enabled) {
        EbmlBuf aud = {0};
        eb_write_float64(&aud, 0xB5, (double)(cfg->audio.sample_rate ? cfg->audio.sample_rate : 48000));
        eb_write_uint(&aud, 0x9F, cfg->audio.channels ? cfg->audio.channels : 2);
        if (cfg->audio.codec == MKV_AUDIO_LPCM)
            eb_write_uint(&aud, 0x6264, cfg->audio.bit_depth ? cfg->audio.bit_depth : 16);

        EbmlBuf trk2 = {0};
        eb_write_uint(&trk2, 0xD7, m->audio_track_num);   /* TrackNumber */
        eb_write_uint(&trk2, 0x73C5, m->audio_track_num); /* TrackUID */
        eb_write_uint(&trk2, 0x83, 2);                    /* TrackType = Audio */
        eb_write_uint(&trk2, 0x9C, 0);                    /* FlagLacing = 0 */
        static const char *ids[] = { "A_PCM/INT/LIT", "A_AAC" };
        eb_write_str(&trk2, 0x86, ids[cfg->audio.codec]);
        if (cfg->audio.codec == MKV_AUDIO_AAC) {
            /* AAC-LC, frequency index 3 (48 kHz), stereo, 1024 samples. */
            static const uint8_t asc[] = { 0x11, 0x90 };
            eb_write_bytes(&trk2, 0x63A2, asc, sizeof(asc));
        }
        if (cfg->audio.delay_samples)
            eb_write_uint(&trk2, 0x56AA, (cfg->audio.delay_samples * 1000000000ULL + 24000) / 48000);
        eb_write_master(&trk2, 0xE1, &aud);
        eb_write_master(&tracks, 0xAE, &trk2);

        free(aud.data);
        free(trk2.data);
    }

    eb_write_master(&top, 0x1654AE6B, &tracks);
    free(tracks.data);

    int rc = top.error ? -1 : buf_write(m, top.data, top.len);
    free(top.data);
    if (rc == 0) m->header_written = true;
    return rc;
}

struct MkvCue {
    uint64_t time_ms;
    uint64_t cluster;
};

static int add_cue(MkvMuxer *m, int64_t pts_ms) {
    if (m->cue_count == m->cue_cap) {
        size_t cap = m->cue_cap ? m->cue_cap * 2 : 64;
        struct MkvCue *cues = realloc(m->cues, cap * sizeof(*cues));
        if (!cues) return -1;
        m->cues = cues;
        m->cue_cap = cap;
    }
    m->cues[m->cue_count++] = (struct MkvCue){ pts_ms, m->cluster_offset };
    return 0;
}

static int write_cues(MkvMuxer *m) {
    EbmlBuf points = {0};
    for (size_t i = 0; i < m->cue_count; ++i) {
        EbmlBuf point = {0}, pos = {0};
        eb_write_uint(&point, 0xB3, m->cues[i].time_ms);
        eb_write_uint(&pos, 0xF7, m->video_track_num);
        eb_write_uint(&pos, 0xF1, m->cues[i].cluster);
        eb_write_master(&point, 0xB7, &pos);
        eb_write_master(&points, 0xBB, &point);
        free(pos.data);
        free(point.data);
    }
    EbmlBuf cues = {0};
    eb_write_master(&cues, 0x1C53BB6B, &points);
    int rc = cues.error ? -1 : buf_write(m, cues.data, cues.len);
    free(points.data);
    free(cues.data);
    return rc;
}

static int start_cluster(MkvMuxer *m, int64_t pts_ms) {
    static const uint8_t UNKNOWN_SIZE_8[8] = {
        0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };
    if (pts_ms < 0) pts_ms = 0;

    EbmlBuf cl = {0};
    eb_write_id(&cl, 0x1F43B675); /* Cluster ID */
    eb_append(&cl, UNKNOWN_SIZE_8, 8);
    eb_write_uint(&cl, 0xE7, (uint64_t)pts_ms); /* Timecode */

    m->cluster_offset = m->bytes_written + m->buf_pos - m->segment_offset;
    int rc = cl.error ? -1 : buf_write(m, cl.data, cl.len);
    free(cl.data);
    if (rc == 0) {
        m->cluster_open = true;
        m->cluster_pts_ms = pts_ms;
    }
    return rc;
}

static int ensure_cluster_for_pts(MkvMuxer *m, int64_t pts_ms, bool allow_split_2s) {
    if (pts_ms < 0) pts_ms = 0;

    if (!m->cluster_open) {
        return start_cluster(m, pts_ms);
    }

    int64_t rel = pts_ms - m->cluster_pts_ms;
    if (rel < -32768 || rel > 30000) {
        return start_cluster(m, pts_ms);
    }
    if (allow_split_2s && rel >= MKV_CLUSTER_INTERVAL_MS) {
        return start_cluster(m, pts_ms);
    }
    return 0;
}

static int write_simple_block(MkvMuxer *m, uint8_t track_num, int64_t pts_ms,
                              uint8_t flags, const uint8_t *payload, size_t payload_len) {
    int64_t rel = pts_ms - m->cluster_pts_ms;
    if (rel < -32768) rel = -32768;
    if (rel > 32767) rel = 32767;
    int16_t rel16 = (int16_t)rel;

    uint8_t header[16];
    size_t hlen = 0;
    hlen += encode_ebml_id(0xA3, header + hlen);
    hlen += encode_vint(4u + payload_len, header + hlen);

    header[hlen++] = (uint8_t)(0x80u | (track_num & 0x7Fu));
    header[hlen++] = (uint8_t)((uint16_t)rel16 >> 8);
    header[hlen++] = (uint8_t)((uint16_t)rel16 & 0xFFu);
    header[hlen++] = flags;

    if (buf_write(m, header, hlen) != 0) return -1;
    return buf_write(m, payload, payload_len);
}

/* Convert Annex-B byte stream (or raw single NALU) into 4-byte length-prefixed AVCC.
 * Strips inline SPS (type 7) and PPS (type 8) when non-empty slice NALUs are present
 * because CodecPrivate already carries SPS/PPS. */
static int convert_annexb_to_avcc(MkvMuxer *m, const uint8_t *src, size_t src_len, size_t *out_len) {
    if (src_len == 0) return -1;

    size_t needed = src_len + 64;
    if (needed > m->avcc_scratch_cap) {
        size_t new_cap = needed < 65536 ? 65536 : needed;
        uint8_t *p = (uint8_t *)realloc(m->avcc_scratch, new_cap);
        if (!p) return -1;
        m->avcc_scratch = p;
        m->avcc_scratch_cap = new_cap;
    }

    size_t dst_pos = 0;
    size_t i = 0;
    bool found_start_code = false;

    while (i < src_len) {
        /* Find start code 00 00 01 or 00 00 00 01 */
        size_t sc_len = 0;
        while (i < src_len) {
            if (i + 3 <= src_len && src[i] == 0 && src[i + 1] == 0 && src[i + 2] == 1) {
                sc_len = 3;
                break;
            }
            if (i + 4 <= src_len && src[i] == 0 && src[i + 1] == 0 && src[i + 2] == 0 && src[i + 3] == 1) {
                sc_len = 4;
                break;
            }
            i++;
        }

        if (sc_len == 0) {
            if (!found_start_code) {
                /* Treat entire buffer as a single raw NALU */
                uint32_t nalu_len = (uint32_t)src_len;
                uint8_t len_be[4] = {
                    (uint8_t)(nalu_len >> 24), (uint8_t)(nalu_len >> 16),
                    (uint8_t)(nalu_len >> 8),  (uint8_t)(nalu_len)
                };
                memcpy(m->avcc_scratch, len_be, 4);
                memcpy(m->avcc_scratch + 4, src, src_len);
                dst_pos = 4 + src_len;
            }
            break;
        }

        found_start_code = true;
        i += sc_len;
        size_t nalu_start = i;

        /* Scan to next start code */
        while (i < src_len) {
            if (i + 3 <= src_len && src[i] == 0 && src[i + 1] == 0 &&
                (src[i + 2] == 1 || (i + 3 < src_len && src[i + 2] == 0 && src[i + 3] == 1))) {
                break;
            }
            i++;
        }

        size_t nalu_len = i - nalu_start;
        if (nalu_len == 0) continue;

        uint8_t nalu_type = src[nalu_start] & 0x1Fu;
        if (nalu_type == 7 || nalu_type == 8) {
            /* SPS/PPS are already stored in CodecPrivate */
            continue;
        }

        if (dst_pos + 4 + nalu_len > m->avcc_scratch_cap) {
            size_t new_cap = (dst_pos + 4 + nalu_len) * 2;
            uint8_t *p = (uint8_t *)realloc(m->avcc_scratch, new_cap);
            if (!p) return -1;
            m->avcc_scratch = p;
            m->avcc_scratch_cap = new_cap;
        }

        uint32_t nl = (uint32_t)nalu_len;
        m->avcc_scratch[dst_pos + 0] = (uint8_t)(nl >> 24);
        m->avcc_scratch[dst_pos + 1] = (uint8_t)(nl >> 16);
        m->avcc_scratch[dst_pos + 2] = (uint8_t)(nl >> 8);
        m->avcc_scratch[dst_pos + 3] = (uint8_t)(nl);
        memcpy(m->avcc_scratch + dst_pos + 4, src + nalu_start, nalu_len);
        dst_pos += 4 + nalu_len;
    }

    if (dst_pos == 0) return -1;
    *out_len = dst_pos;
    return 0;
}

int mkv_muxer_open(MkvMuxer *m, const char *path, const MkvConfig *cfg) {
    if (!m) return MKV_OPEN_CONFIG;
    memset(m, 0, sizeof(*m));
    m->fd = -1;
    if (!path || !cfg || (!cfg->video.enabled && !cfg->audio.enabled)) return MKV_OPEN_CONFIG;
    if (cfg->audio.enabled) {
        if ((unsigned)cfg->audio.codec > MKV_AUDIO_AAC) return MKV_OPEN_CONFIG;
        if (cfg->audio.codec == MKV_AUDIO_LPCM && cfg->audio.delay_samples) return MKV_OPEN_CONFIG;
        if (cfg->audio.codec != MKV_AUDIO_LPCM &&
            (cfg->audio.sample_rate != 48000 || cfg->audio.channels != 2)) return MKV_OPEN_CONFIG;
    }

    m->buf = (uint8_t *)malloc(MKV_WRITE_BUF_SIZE);
    if (!m->buf) return MKV_OPEN_BUFFER;

    m->fd = platform_open_write(path, cfg->exclusive_create, &m->open_error);
    if (m->fd < 0) {
        free(m->buf);
        m->buf = NULL;
        return m->fd;
    }

    m->video_enabled = cfg->video.enabled;
    m->audio_enabled = cfg->audio.enabled;
    m->audio = cfg->audio;
    m->video_frame_ms = cfg->video.fps ? 1000.0 / cfg->video.fps : 0;
    m->video_track_num = cfg->video.enabled ? 1 : 0;
    m->audio_track_num = cfg->video.enabled ? 2 : 1;

    if (write_headers(m, cfg) != 0) {
        mkv_muxer_close(m);
        return MKV_OPEN_HEADERS;
    }
    return 0;
}

int mkv_muxer_write_video_annexb(MkvMuxer *m, int64_t pts_ms, bool is_keyframe,
                                 const uint8_t *data, size_t size) {
    if (!m || !m->video_enabled || !data || size == 0) return -1;

    size_t avcc_len = 0;
    if (convert_annexb_to_avcc(m, data, size, &avcc_len) != 0) {
        return -1;
    }

    if (ensure_cluster_for_pts(m, pts_ms, is_keyframe) != 0) {
        return -1;
    }

    uint8_t flags = is_keyframe ? 0x80u : 0x00u;
    if (is_keyframe && add_cue(m, pts_ms) != 0) return -1;
    double end_ms = pts_ms + m->video_frame_ms;
    if (end_ms > m->duration_ms) m->duration_ms = end_ms;
    return write_simple_block(m, m->video_track_num, pts_ms, flags, m->avcc_scratch, avcc_len);
}

static int write_audio(MkvMuxer *m, int64_t pts_ms, const uint8_t *data, size_t size,
                       uint32_t frames, uint32_t discard) {
    if (pts_ms < 0 || discard >= frames || ensure_cluster_for_pts(m, pts_ms, !m->video_enabled))
        return -1;
    int rc;
    if (!discard) {
        rc = write_simple_block(m, m->audio_track_num, pts_ms, 0x80u, data, size);
    } else {
        /* DiscardPadding is a signed nanosecond count and requires a BlockGroup. */
        int16_t rel = (int16_t)(pts_ms - m->cluster_pts_ms);
        uint8_t header[] = { (uint8_t)(0x80 | m->audio_track_num),
                             (uint8_t)((uint16_t)rel >> 8), (uint8_t)rel, 0 };
        EbmlBuf group = {0}, wrapper = {0};
        eb_write_id(&group, 0xA1);
        eb_write_vint(&group, sizeof(header) + size);
        eb_append(&group, header, sizeof(header));
        eb_append(&group, data, size);
        uint64_t ns = (discard * 1000000000ULL + 24000) / 48000;
        uint8_t padding[8];
        for (unsigned i = 0; i < 8; ++i) padding[7-i] = (uint8_t)(ns >> (8*i));
        eb_write_bytes(&group, 0x75A2, padding, sizeof(padding));
        eb_write_master(&wrapper, 0xA0, &group);
        rc = wrapper.error ? -1 : buf_write(m, wrapper.data, wrapper.len);
        free(wrapper.data);
        free(group.data);
    }
    if (rc != 0) return -1;
    ++m->audio_packets;
    uint32_t hz = m->audio.sample_rate ? m->audio.sample_rate : 48000;
    double end_ms = pts_ms + ((double)frames - discard - m->audio.delay_samples) * 1000.0 / hz;
    if (end_ms > m->duration_ms) m->duration_ms = end_ms;
    return 0;
}

int mkv_muxer_write_audio_pcm(MkvMuxer *m, int64_t pts_ms,
                              const void *pcm, size_t size_bytes) {
    if (!m || !m->audio_enabled || m->audio.codec != MKV_AUDIO_LPCM || !pcm || !size_bytes)
        return -1;
    size_t channels = m->audio.channels ? m->audio.channels : 2;
    size_t bytes = channels * (((m->audio.bit_depth ? m->audio.bit_depth : 16) + 7) / 8);
    if (size_bytes % bytes || size_bytes / bytes > UINT32_MAX) return -1;
    return write_audio(m, pts_ms, pcm, size_bytes, (uint32_t)(size_bytes / bytes), 0);
}

int mkv_muxer_write_audio_packet(MkvMuxer *m, MkvAudioCodec codec, int64_t pts_ms,
                                const uint8_t *data, size_t size, uint32_t discard_samples) {
    if (!m || !m->audio_enabled || m->audio.codec != codec || !data || !size) return -1;
    if (codec != MKV_AUDIO_AAC || size > 1536) return -1;
    return write_audio(m, pts_ms, data, size, 1024, discard_samples);
}

int mkv_muxer_flush(MkvMuxer *m) {
    return buf_flush(m);
}

int mkv_muxer_close(MkvMuxer *m) {
    if (!m) return -1;
    int rc = 0;
    if (m->fd >= 0) {
        if (m->write_failed || (m->cue_count && write_cues(m) != 0) || buf_flush(m) != 0) rc = -1;
        if (!rc && m->header_written && m->duration_ms > 0) {
            EbmlBuf duration = {0};
            eb_write_float64(&duration, 0x4489, m->duration_ms);
            if (duration.error || duration.len != 11 || platform_seek(m->fd, m->duration_offset) ||
                platform_write_all(m->fd, duration.data, duration.len)) rc = -1;
            free(duration.data);
        }
        if (platform_close(m->fd) != 0) rc = -1;
        m->fd = -1;
    }
    free(m->buf);
    free(m->cues);
    m->cues = NULL;
    m->buf = NULL;
    free(m->avcc_scratch);
    m->avcc_scratch = NULL;
    m->avcc_scratch_cap = 0;
    return rc;
}
