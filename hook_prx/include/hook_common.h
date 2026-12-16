#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <atomic>

#include <Common.h>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>
#include <orbis/AudioOut.h>

#include "shm_ring.h"

#define HOOK_ATTR_PUBLIC __attribute__((visibility("default")))
#define HOOK_ATTR_HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

#define DEFINE_ALIGNED_ENTRY(name, implementation)                                \
    extern "C" __attribute__((naked, visibility("default")))                    \
    int32_t name(int32_t argc __attribute__((unused)),                            \
                 const char *argv[] __attribute__((unused)))                      \
    {                                                                             \
        __asm__ volatile(                                                         \
            "pushq %rbp\n\t"                                                      \
            ".cfi_adjust_cfa_offset 8\n\t"                                        \
            ".cfi_offset %rbp, -16\n\t"                                           \
            "movq %rsp, %rbp\n\t"                                                 \
            ".cfi_def_cfa_register %rbp\n\t"                                      \
            "andq $-16, %rsp\n\t"                                                 \
            "callq " #implementation "\n\t"                                       \
            "movq %rbp, %rsp\n\t"                                                 \
            "popq %rbp\n\t"                                                       \
            ".cfi_def_cfa %rsp, 8\n\t"                                            \
            ".cfi_restore %rbp\n\t"                                               \
            "retq\n\t");                                                          \
    }

#define MAX_TRACKED_BUFFERS 16
#define MAX_AUDIO_PORTS     16

struct VideoBufferInfo {
    std::atomic<uint64_t> addr{0};
    std::atomic<uint32_t> width{0};
    std::atomic<uint32_t> height{0};
    std::atomic<uint32_t> pitch{0};
    std::atomic<uint32_t> format{0};
    std::atomic<uint32_t> tiling_mode{0};
};

struct AudioPortInfo {
    std::atomic<int32_t>  handle{-1};
    std::atomic<int32_t>  port_type{-1};
    std::atomic<uint32_t> grain{0};
    std::atomic<uint32_t> sample_rate{0};
    std::atomic<uint32_t> param_format{0};
};

struct HookDiagSnapshot {
    uint64_t register_calls;
    uint64_t total_flips;
    uint64_t captured_flips;
    uint64_t last_flip_pts_us;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t pixel_format;
    uint32_t tiling_mode;
    uint64_t last_buffer_addr;
    int32_t  main_audio_handle;
    uint32_t audio_grain;
    uint32_t audio_rate;
    uint32_t audio_format;
    uint64_t audio_packets;
    uint64_t audio_frames;
};

void hook_get_diag_snapshot(HookDiagSnapshot *out);
void hook_set_shm(ShmRingBuffer *shm);
void hook_set_virtual_query(int32_t (*fn)(const void *, int32_t, void *, uint64_t));

extern "C" {

extern int32_t (*sceVideoOutRegisterBuffersPtr)(int32_t handle, int32_t startIndex,
                                                void *const *addresses, int32_t bufferNum,
                                                const OrbisVideoOutBufferAttribute *attribute);
extern int32_t (*sceVideoOutSubmitFlipPtr)(int32_t handle, int32_t bufferIndex,
                                           int32_t flipMode, int64_t flipArg);
extern int32_t (*sceGnmSubmitAndFlipCommandBuffersPtr)(uint32_t count, void *dcbGpuAddrs[],
                                                       uint32_t *dcbSizesInBytes, void *ccbGpuAddrs[],
                                                       uint32_t *ccbSizesInBytes, uint32_t videoOutHandle,
                                                       uint32_t displayBufferIndex, uint32_t flipMode,
                                                       int64_t flipArg);
extern int32_t (*sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr)(uint32_t workload, uint32_t count,
                                                                  void *dcbGpuAddrs[], uint32_t *dcbSizesInBytes,
                                                                  void *ccbGpuAddrs[], uint32_t *ccbSizesInBytes,
                                                                  uint32_t videoOutHandle, uint32_t displayBufferIndex,
                                                                  uint32_t flipMode, int64_t flipArg);

extern int32_t (*sceAudioOutOpenPtr)(OrbisUserServiceUserId userId, enum OrbisAudioOutPort type,
                                     int32_t index, uint32_t len, uint32_t freq, uint32_t param);
extern int32_t (*sceAudioOutClosePtr)(int32_t handle);
extern int32_t (*sceAudioOutOutputPtr)(int32_t handle, const void *ptr);
extern int32_t (*sceAudioOutOutputsPtr)(OrbisAudioOutOutputParam *param, uint32_t num);

int32_t sceVideoOutRegisterBuffersPtr_hook(int32_t handle, int32_t startIndex,
                                           void *const *addresses, int32_t bufferNum,
                                           const OrbisVideoOutBufferAttribute *attribute);
int32_t sceVideoOutSubmitFlipPtr_hook(int32_t handle, int32_t bufferIndex,
                                      int32_t flipMode, int64_t flipArg);
int32_t sceGnmSubmitAndFlipCommandBuffersPtr_hook(uint32_t count, void *dcbGpuAddrs[],
                                                  uint32_t *dcbSizesInBytes, void *ccbGpuAddrs[],
                                                  uint32_t *ccbSizesInBytes, uint32_t videoOutHandle,
                                                  uint32_t displayBufferIndex, uint32_t flipMode,
                                                  int64_t flipArg);
int32_t sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr_hook(uint32_t workload, uint32_t count,
                                                             void *dcbGpuAddrs[], uint32_t *dcbSizesInBytes,
                                                             void *ccbGpuAddrs[], uint32_t *ccbSizesInBytes,
                                                             uint32_t videoOutHandle, uint32_t displayBufferIndex,
                                                             uint32_t flipMode, int64_t flipArg);

int32_t sceAudioOutOpenPtr_hook(OrbisUserServiceUserId userId, enum OrbisAudioOutPort type,
                                int32_t index, uint32_t len, uint32_t freq, uint32_t param);
int32_t sceAudioOutClosePtr_hook(int32_t handle);
int32_t sceAudioOutOutputPtr_hook(int32_t handle, const void *ptr);
int32_t sceAudioOutOutputsPtr_hook(OrbisAudioOutOutputParam *param, uint32_t num);

HOOK_EXTERN(sceVideoOutRegisterBuffersPtr);
HOOK_EXTERN(sceVideoOutSubmitFlipPtr);
HOOK_EXTERN(sceGnmSubmitAndFlipCommandBuffersPtr);
HOOK_EXTERN(sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr);
HOOK_EXTERN(sceAudioOutOpenPtr);
HOOK_EXTERN(sceAudioOutClosePtr);
HOOK_EXTERN(sceAudioOutOutputPtr);
HOOK_EXTERN(sceAudioOutOutputsPtr);

} // extern "C"
