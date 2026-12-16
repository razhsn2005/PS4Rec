#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VideoPipeline VideoPipeline;

VideoPipeline *video_pipeline_create(uint32_t out_width, uint32_t out_height,
                                     uint32_t fps, uint32_t bitrate_kbps,
                                     uint32_t gop, const char **failure_stage);

void video_pipeline_destroy(VideoPipeline *vp);

/* Returns raw SPS/PPS bytes (with Annex-B start codes) extracted during initialization. */
void video_pipeline_get_headers(const VideoPipeline *vp,
                                const uint8_t **sps, size_t *sps_size,
                                const uint8_t **pps, size_t *pps_size);

/* Untiles (if tiling_mode == 0), scales (if src != 1920x1080), converts BGRA/ABGR -> I420,
 * and encodes a single AVC frame. Output pointer remains valid until next encode call. */
int video_pipeline_encode_frame(VideoPipeline *vp,
                                const uint8_t *src, size_t src_bytes,
                                uint32_t src_w, uint32_t src_h, uint32_t src_pitch_px,
                                uint32_t tiling_mode, uint32_t pixel_format,
                                bool is_neo,
                                const uint8_t **out_annexb, size_t *out_size,
                                bool *out_is_keyframe);

#ifdef __cplusplus
}
#endif
