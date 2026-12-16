#include "ps4_detile.h"

#include <string.h>

const Ps4TileParams kPs4TileParamsBase = {
    0xc, 8, 1, 1, 16, 128, 64, 1920, 512, 8, 3, 4
};

const Ps4TileParams kPs4TileParamsNeo = {
    0x12, 16, 1, 2, 8, 128, 128, 1920, 512, 8, 4, 3
};

static inline uint32_t get_element_index32(uint32_t x, uint32_t y) {
    uint32_t elem = 0;
    elem |= ((x >> 0) & 0x1u) << 0;
    elem |= ((x >> 1) & 0x1u) << 1;
    elem |= ((y >> 0) & 0x1u) << 2;
    elem |= ((x >> 2) & 0x1u) << 3;
    elem |= ((y >> 1) & 0x1u) << 4;
    elem |= ((y >> 2) & 0x1u) << 5;
    return elem;
}

static inline uint32_t get_pipe_index(uint32_t x, uint32_t y, const Ps4TileParams *p) {
    uint32_t pipe = 0;
    pipe |= (((x >> 3) ^ (y >> 3) ^ (x >> 4)) & 0x1u) << 0;
    pipe |= (((x >> 4) ^ (y >> 4))            & 0x1u) << 1;
    pipe |= (((x >> 5) ^ (y >> 5))            & 0x1u) << 2;
    if (p->pipeConfig == 0x12u) {
        pipe |= (((x >> 6) ^ (y >> 5)) & 0x1u) << 3;
    }
    return pipe;
}

static inline uint32_t fast_int_log2(uint32_t i) {
    uint32_t log2 = 0;
    while ((i >>= 1) != 0) log2++;
    return log2;
}

static inline uint32_t get_bank_index(uint32_t x, uint32_t y, const Ps4TileParams *p) {
    const uint32_t x_shift_offset = fast_int_log2(p->bankWidth * p->numPipes);
    const uint32_t y_shift_offset = fast_int_log2(p->bankHeight);
    const uint32_t xs = x >> x_shift_offset;
    const uint32_t ys = y >> y_shift_offset;
    uint32_t bank = 0;
    if (p->numBanks == 8u) {
        bank |= (((xs >> 3) ^ (ys >> 5))             & 0x1u) << 0;
        bank |= (((xs >> 4) ^ (ys >> 4) ^ (ys >> 5)) & 0x1u) << 1;
        bank |= (((xs >> 5) ^ (ys >> 3))             & 0x1u) << 2;
        return bank;
    }
    bank |= (((xs >> 3) ^ (ys >> 6))             & 0x1u) << 0;
    bank |= (((xs >> 4) ^ (ys >> 5) ^ (ys >> 6)) & 0x1u) << 1;
    bank |= (((xs >> 5) ^ (ys >> 4))             & 0x1u) << 2;
    bank |= (((xs >> 6) ^ (ys >> 3))             & 0x1u) << 3;
    return bank;
}

uint64_t ps4_get_tiled_element_byte_offset(const Ps4TileParams *p, uint32_t x, uint32_t y) {
    uint64_t element_index = get_element_index32(x, y);
    uint64_t pipe = get_pipe_index(x, y, p);
    uint64_t bank = get_bank_index(x, y, p);

    uint32_t tile_bytes = (8u * 8u * 1u * 32u * 1u + 7u) / 8u; /* 256 */
    uint64_t element_offset = element_index * 32ULL;

    uint64_t macro_tile_bytes = (uint64_t)(p->macroTileWidth / 8u) * (p->macroTileHeight / 8u)
                                * tile_bytes / (p->numPipes * p->numBanks);
    uint64_t macro_tiles_per_row = p->paddedWidth / p->macroTileWidth;
    uint64_t macro_tile_row_index = y / p->macroTileHeight;
    uint64_t macro_tile_column_index = x / p->macroTileWidth;
    uint64_t macro_tile_index = (macro_tile_row_index * macro_tiles_per_row) + macro_tile_column_index;
    uint64_t macro_tile_offset = macro_tile_index * macro_tile_bytes;

    uint64_t tile_row_index = (y / 8u) % p->bankHeight;
    uint64_t tile_column_index = ((x / 8u) / p->numPipes) % p->bankWidth;
    uint64_t tile_index = (tile_row_index * p->bankWidth) + tile_column_index;
    uint64_t tile_offset = tile_index * tile_bytes;

    uint64_t total_offset = (macro_tile_offset + tile_offset) * 8ULL + element_offset;
    uint64_t bit_offset = total_offset & 0x7ULL;
    total_offset /= 8ULL;

    uint32_t pipe_interleave_mask = (1u << p->pipeInterleaveBits) - 1u;
    uint64_t pipe_interleave_offset = total_offset & pipe_interleave_mask;
    uint64_t offset = total_offset >> p->pipeInterleaveBits;

    uint64_t final_byte_offset = pipe_interleave_offset |
        (pipe   << (p->pipeInterleaveBits)) |
        (bank   << (p->pipeInterleaveBits + p->pipeBits)) |
        (offset << (p->pipeInterleaveBits + p->pipeBits + p->bankBits));

    return ((final_byte_offset << 3) | bit_offset) / 8ULL;
}

void ps4_detile_frame32(const uint8_t *src, size_t src_bytes,
                        uint8_t *dst, uint32_t dst_stride_bytes,
                        uint32_t width, uint32_t height, uint32_t pitch_pixels,
                        bool is_neo) {
    if (!src || !dst || width == 0 || height == 0) return;

    Ps4TileParams p = is_neo ? kPs4TileParamsNeo : kPs4TileParamsBase;
    if (pitch_pixels >= p.macroTileWidth && (pitch_pixels % p.macroTileWidth) == 0) {
        p.paddedWidth = pitch_pixels;
    } else if (pitch_pixels > 0) {
        p.paddedWidth = ((pitch_pixels + p.macroTileWidth - 1u) / p.macroTileWidth) * p.macroTileWidth;
    }

    const uint32_t x_blocks = width / 8u;
    const uint32_t x_tail_start = x_blocks * 8u;

    for (uint32_t y = 0; y < height; y++) {
        uint8_t *row_dst = dst + (size_t)y * dst_stride_bytes;

        /* Within an 8x8 microtile, pixels [0..3] and [4..7] on row y are each
         * 16 contiguous bytes separated by +32 bytes (elem bit 3 = x[2]). */
        for (uint32_t bx = 0; bx < x_blocks; bx++) {
            uint32_t x = bx * 8u;
            uint64_t off0 = ps4_get_tiled_element_byte_offset(&p, x, y);
            uint64_t off4 = off0 + 32ULL;

            if (off0 + 16ULL <= src_bytes) {
                memcpy(row_dst + (size_t)x * 4u, src + off0, 16);
            } else {
                memset(row_dst + (size_t)x * 4u, 0, 16);
            }
            if (off4 + 16ULL <= src_bytes) {
                memcpy(row_dst + (size_t)(x + 4u) * 4u, src + off4, 16);
            } else {
                memset(row_dst + (size_t)(x + 4u) * 4u, 0, 16);
            }
        }

        for (uint32_t x = x_tail_start; x < width; x++) {
            uint64_t off = ps4_get_tiled_element_byte_offset(&p, x, y);
            if (off + 4ULL <= src_bytes) {
                memcpy(row_dst + (size_t)x * 4u, src + off, 4);
            } else {
                memset(row_dst + (size_t)x * 4u, 0, 4);
            }
        }
    }
}
