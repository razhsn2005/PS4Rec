#include <windows.h>
#include <stdio.h>
#include <math.h>
#include "shm_ring.h"

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    HANDLE file = CreateFileA(argv[1], GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 1;
    HANDLE mapping = CreateFileMappingA(file, NULL, PAGE_READWRITE, 0, 0, NULL);
    ShmRingBuffer *ring = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ShmRingBuffer));
    if (!ring || !shm_ring_is_active(ring) || ring->version != PS4REC_SHM_VERSION) return 2;
    int16_t pcm[1600];
    for (unsigned frame = 0; frame < 120; frame++) {
        unsigned timeout = 0;
        while (ring->video_write_idx - ring->video_read_idx >= PS4REC_VIDEO_SLOTS) {
            if (++timeout > 5000 || !shm_ring_is_active(ring)) return 3;
            Sleep(1);
        }
        ShmVideoSlot *slot = shm_video_try_acquire_write(ring);
        if (!slot) return 4;
        slot->pts_us = 1000000 + frame * 1000000ULL / 30;
        slot->width = slot->pitch = 1280;
        slot->height = 720;
        slot->tiling_mode = 1;
        slot->pixel_format = 0;
        slot->data_bytes = 1280 * 720 * 4;
        memset(slot->frame_data, 32, slot->data_bytes);
        memset(slot->frame_data + frame * 6 * 1280 * 4, 235, 6 * 1280 * 4);
        for (unsigned part = 0; part < 2; part++) {
            unsigned start = frame * 1600 + part * 800;
            for (unsigned i = 0; i < 800; i++) {
                pcm[2*i] = pcm[2*i+1] = 9000 * sin(6.283185307 * 440 * (start+i) / 48000);
            }
            if (!shm_audio_push(ring, 1000000 + start * 1000000ULL / 48000, 800, 2, pcm)) return 5;
        }
        shm_video_commit_write(ring);
        Sleep(33);
    }
    __atomic_store_n(&ring->state, PS4REC_STATE_STOPPING, __ATOMIC_RELEASE);
    for (int i=0; i<500 && ring->state != PS4REC_STATE_IDLE; i++) Sleep(10);
    printf("state=%u frames=%u audio=%u\n", ring->state, ring->video_read_idx, ring->audio_read_idx);
    return ring->video_read_idx != 120 || ring->audio_read_idx != 240;
}

