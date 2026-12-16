#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Ps4TileParams {
    uint32_t pipeConfig;
    uint32_t numPipes;
    uint32_t bankWidth;
    uint32_t bankHeight;
    uint32_t numBanks;
    uint32_t macroTileWidth;
    uint32_t macroTileHeight;
    uint32_t paddedWidth;
    uint32_t tileSplitBytes;
    uint32_t pipeInterleaveBits;
    uint32_t pipeBits;
    uint32_t bankBits;
} Ps4TileParams;

extern const Ps4TileParams kPs4TileParamsBase;
extern const Ps4TileParams kPs4TileParamsNeo;

uint64_t ps4_get_tiled_element_byte_offset(const Ps4TileParams *p, uint32_t x, uint32_t y);

/* Untiles a PS4 display-tiled 32bpp framebuffer into linear BGRA/RGBA (dst_stride = width * 4). */
void ps4_detile_frame32(const uint8_t *src, size_t src_bytes,
                        uint8_t *dst, uint32_t dst_stride_bytes,
                        uint32_t width, uint32_t height, uint32_t pitch_pixels,
                        bool is_neo);

#ifdef __cplusplus
}
#endif
