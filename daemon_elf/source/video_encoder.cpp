#include "video_encoder.h"
#include "ps4_detile.h"

#include <stdlib.h>
#include <string.h>

#include <libyuv/convert.h>
#include <libyuv/scale_argb.h>

#define H264E_MAX_THREADS 0
#define H264E_SVC_API 1
#include "minih264e.h"

#define ORBIS_FMT_A8B8G8R8_SRGB 0x80002200u

struct VideoPipeline {
    uint32_t out_w;
    uint32_t out_h;
    uint32_t fps;
    uint32_t bitrate_kbps;
    uint32_t gop;
    uint64_t frame_index;

    uint8_t *linear_buf;
    size_t   linear_buf_cap;
    uint8_t *scaled_buf;
    size_t   scaled_buf_cap;
    uint8_t *yuv_buf;

    H264E_create_param_t create_param;
    H264E_run_param_t    run_param;
    H264E_persist_t     *enc;
    H264E_scratch_t     *scratch;

    uint8_t sps[128];
    size_t  sps_size;
    uint8_t pps[128];
    size_t  pps_size;
};

static void *aligned_alloc64(size_t size) {
    size_t aligned = (size + 63u) & ~(size_t)63u;
#if defined(_WIN32)
    return _aligned_malloc(aligned, 64);
#else
    return aligned_alloc(64, aligned);
#endif
}

static void aligned_free64(void *p) {
#if defined(_WIN32)
    _aligned_free(p);
#else
    free(p);
#endif
}

static void extract_sps_pps(const uint8_t *data, size_t size, VideoPipeline *vp) {
    size_t i = 0;
    while (i < size) {
        size_t sc = 0;
        if (i + 4 <= size && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1) {
            sc = 4;
        } else if (i + 3 <= size && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            sc = 3;
        }
        if (sc == 0) {
            i++;
            continue;
        }

        size_t nalu_start = i + sc;
        size_t j = nalu_start;
        while (j < size) {
            if (j + 3 <= size && data[j] == 0 && data[j + 1] == 0 &&
                (data[j + 2] == 1 || (j + 3 < size && data[j + 2] == 0 && data[j + 3] == 1))) {
                break;
            }
            j++;
        }

        size_t nalu_len = j - nalu_start;
        if (nalu_len > 0) {
            uint8_t nalu_type = data[nalu_start] & 0x1Fu;
            if (nalu_type == 7 && nalu_len <= sizeof(vp->sps)) {
                memcpy(vp->sps, data + nalu_start, nalu_len);
                vp->sps_size = nalu_len;
            } else if (nalu_type == 8 && nalu_len <= sizeof(vp->pps)) {
                memcpy(vp->pps, data + nalu_start, nalu_len);
                vp->pps_size = nalu_len;
            }
        }
        i = j;
    }
}

VideoPipeline *video_pipeline_create(uint32_t out_width, uint32_t out_height,
                                     uint32_t fps, uint32_t bitrate_kbps,
                                     uint32_t gop, const char **failure_stage) {
    const char *stage = "pipeline allocation";
    if (!failure_stage) failure_stage = &stage;
    *failure_stage = stage;
    VideoPipeline *vp = (VideoPipeline *)calloc(1, sizeof(VideoPipeline));
    if (!vp) return nullptr;

    vp->out_w        = out_width;
    vp->out_h        = out_height;
    vp->fps          = fps ? fps : 30;
    vp->bitrate_kbps = bitrate_kbps ? bitrate_kbps : 10000;
    vp->gop          = gop ? gop : 60;

    vp->scaled_buf_cap = (size_t)out_width * out_height * 4u;
    *failure_stage = "I420 buffer allocation";
    vp->yuv_buf        = (uint8_t *)aligned_alloc64((size_t)out_width * out_height * 3u / 2u);

    if (!vp->yuv_buf) {
        video_pipeline_destroy(vp);
        return nullptr;
    }

    memset(&vp->create_param, 0, sizeof(vp->create_param));
    vp->create_param.width            = (int)out_width;
    vp->create_param.height           = (int)out_height;
    vp->create_param.gop              = (int)vp->gop;
    vp->create_param.vbv_size_bytes   = (int)((vp->bitrate_kbps * 1000u / 8u) * 2u);
    vp->create_param.const_input_flag = 1; /* Required when height=1080 (not multiple of 16) */
    vp->create_param.num_layers       = 1;

    int sizeof_persist = 0, sizeof_scratch = 0;
    *failure_stage = "minih264 memory sizing";
    if (H264E_sizeof(&vp->create_param, &sizeof_persist, &sizeof_scratch) != H264E_STATUS_SUCCESS) {
        video_pipeline_destroy(vp);
        return nullptr;
    }

    *failure_stage = "minih264 state allocation";
    vp->enc     = (H264E_persist_t *)aligned_alloc64((size_t)sizeof_persist);
    vp->scratch = (H264E_scratch_t *)aligned_alloc64((size_t)sizeof_scratch);
    if (!vp->enc || !vp->scratch) {
        video_pipeline_destroy(vp);
        return nullptr;
    }

    *failure_stage = "minih264 initialization";
    if (H264E_init(vp->enc, &vp->create_param) != H264E_STATUS_SUCCESS) {
        video_pipeline_destroy(vp);
        return nullptr;
    }

    memset(&vp->run_param, 0, sizeof(vp->run_param));
    vp->run_param.encode_speed        = H264E_SPEED_FASTEST;
    vp->run_param.desired_frame_bytes = (int)((vp->bitrate_kbps * 1000u / 8u) / vp->fps);
    vp->run_param.qp_min              = 18;
    vp->run_param.qp_max              = 46;

    /* Probe SPS/PPS by encoding one black frame, then re-initialize encoder state cleanly. */
    memset(vp->yuv_buf, 0, (size_t)out_width * out_height);
    memset(vp->yuv_buf + (size_t)out_width * out_height, 128, (size_t)out_width * out_height / 2u);

    H264E_io_yuv_t yuv;
    yuv.yuv[0]    = vp->yuv_buf;
    yuv.yuv[1]    = vp->yuv_buf + (size_t)out_width * out_height;
    yuv.yuv[2]    = yuv.yuv[1] + ((size_t)out_width * out_height / 4u);
    yuv.stride[0] = (int)out_width;
    yuv.stride[1] = (int)(out_width / 2u);
    yuv.stride[2] = (int)(out_width / 2u);

    vp->run_param.frame_type = H264E_FRAME_TYPE_KEY;
    unsigned char *probe_data = nullptr;
    int probe_size = 0;
    *failure_stage = "minih264 header probe";
    if (H264E_encode(vp->enc, vp->scratch, &vp->run_param, &yuv, &probe_data, &probe_size) != H264E_STATUS_SUCCESS) {
        video_pipeline_destroy(vp);
        return nullptr;
    }
    extract_sps_pps(probe_data, (size_t)probe_size, vp);

    *failure_stage = "H.264 SPS/PPS extraction";
    if (vp->sps_size == 0 || vp->pps_size == 0) {
        video_pipeline_destroy(vp);
        return nullptr;
    }
    *failure_stage = "minih264 reset after header probe";
    if (H264E_init(vp->enc, &vp->create_param) != H264E_STATUS_SUCCESS) {
        video_pipeline_destroy(vp);
        return nullptr;
    }

    vp->run_param.frame_type = 0;
    *failure_stage = nullptr;
    return vp;
}

void video_pipeline_destroy(VideoPipeline *vp) {
    if (!vp) return;
    if (vp->linear_buf) aligned_free64(vp->linear_buf);
    if (vp->scaled_buf) aligned_free64(vp->scaled_buf);
    if (vp->yuv_buf)    aligned_free64(vp->yuv_buf);
    if (vp->enc)        aligned_free64(vp->enc);
    if (vp->scratch)    aligned_free64(vp->scratch);
    free(vp);
}

void video_pipeline_get_headers(const VideoPipeline *vp,
                                const uint8_t **sps, size_t *sps_size,
                                const uint8_t **pps, size_t *pps_size) {
    if (!vp) return;
    if (sps)      *sps      = vp->sps;
    if (sps_size) *sps_size = vp->sps_size;
    if (pps)      *pps      = vp->pps;
    if (pps_size) *pps_size = vp->pps_size;
}

int video_pipeline_encode_frame(VideoPipeline *vp,
                                const uint8_t *src, size_t src_bytes,
                                uint32_t src_w, uint32_t src_h, uint32_t src_pitch_px,
                                uint32_t tiling_mode, uint32_t pixel_format,
                                bool is_neo,
                                const uint8_t **out_annexb, size_t *out_size,
                                bool *out_is_keyframe) {
    if (!vp || !src || src_w == 0 || src_h == 0) return -1;

    uint32_t pitch_px = (src_pitch_px >= src_w) ? src_pitch_px : src_w;
    if (pitch_px > INT32_MAX / 4u || src_h > INT32_MAX ||
        src_bytes / (pitch_px * 4u) < src_h) return -1;
    const uint8_t *linear_ptr = nullptr;
    int linear_stride = (int)(src_w * 4u);

    if (tiling_mode == 0u) {
        size_t need = (size_t)src_w * src_h * 4u;
        if (need > vp->linear_buf_cap) {
            uint8_t *nb = (uint8_t *)aligned_alloc64(need);
            if (!nb) return -1;
            aligned_free64(vp->linear_buf);
            vp->linear_buf = nb;
            vp->linear_buf_cap = need;
        }
        ps4_detile_frame32(src, src_bytes, vp->linear_buf, (uint32_t)linear_stride,
                           src_w, src_h, pitch_px, is_neo);
        linear_ptr = vp->linear_buf;
    } else {
        linear_ptr = src;
        linear_stride = (int)(pitch_px * 4u);
    }

    const uint8_t *ready_ptr = linear_ptr;
    int ready_stride = linear_stride;

    if (src_w != vp->out_w || src_h != vp->out_h) {
        if (!vp->scaled_buf) {
            vp->scaled_buf = (uint8_t *)aligned_alloc64(vp->scaled_buf_cap);
            if (!vp->scaled_buf) return -1;
        }
        int dst_stride = (int)(vp->out_w * 4u);
        if (libyuv::ARGBScale(linear_ptr, linear_stride, (int)src_w, (int)src_h,
                              vp->scaled_buf, dst_stride, (int)vp->out_w, (int)vp->out_h,
                              libyuv::kFilterBilinear) != 0) {
            return -1;
        }
        ready_ptr = vp->scaled_buf;
        ready_stride = dst_stride;
    }

    uint8_t *y_plane = vp->yuv_buf;
    uint8_t *u_plane = y_plane + (size_t)vp->out_w * vp->out_h;
    uint8_t *v_plane = u_plane + ((size_t)vp->out_w * vp->out_h / 4u);
    int y_stride = (int)vp->out_w;
    int uv_stride = (int)(vp->out_w / 2u);

    int cvt_rc = 0;
    if (pixel_format == ORBIS_FMT_A8B8G8R8_SRGB) {
        cvt_rc = libyuv::ABGRToI420(ready_ptr, ready_stride,
                                    y_plane, y_stride, u_plane, uv_stride, v_plane, uv_stride,
                                    (int)vp->out_w, (int)vp->out_h);
    } else {
        cvt_rc = libyuv::ARGBToI420(ready_ptr, ready_stride,
                                    y_plane, y_stride, u_plane, uv_stride, v_plane, uv_stride,
                                    (int)vp->out_w, (int)vp->out_h);
    }
    if (cvt_rc != 0) return -1;

    bool is_key = (vp->frame_index % vp->gop) == 0;
    vp->run_param.frame_type = is_key ? H264E_FRAME_TYPE_KEY : H264E_FRAME_TYPE_P;

    H264E_io_yuv_t yuv;
    yuv.yuv[0]    = y_plane;
    yuv.yuv[1]    = u_plane;
    yuv.yuv[2]    = v_plane;
    yuv.stride[0] = y_stride;
    yuv.stride[1] = uv_stride;
    yuv.stride[2] = uv_stride;

    unsigned char *coded = nullptr;
    int coded_bytes = 0;
    if (H264E_encode(vp->enc, vp->scratch, &vp->run_param, &yuv, &coded, &coded_bytes) != H264E_STATUS_SUCCESS) {
        return -1;
    }

    vp->frame_index++;
    *out_annexb      = coded;
    *out_size        = (size_t)coded_bytes;
    *out_is_keyframe = is_key;
    return 0;
}
