#include "hook_common.h"

#include <string.h>

extern "C" {

int32_t (*sceVideoOutRegisterBuffersPtr)(int32_t handle, int32_t startIndex,
                                         void *const *addresses, int32_t bufferNum,
                                         const OrbisVideoOutBufferAttribute *attribute) = nullptr;
int32_t (*sceVideoOutSubmitFlipPtr)(int32_t handle, int32_t bufferIndex,
                                    int32_t flipMode, int64_t flipArg) = nullptr;
int32_t (*sceGnmSubmitAndFlipCommandBuffersPtr)(uint32_t count, void *dcbGpuAddrs[],
                                                uint32_t *dcbSizesInBytes, void *ccbGpuAddrs[],
                                                uint32_t *ccbSizesInBytes, uint32_t videoOutHandle,
                                                uint32_t displayBufferIndex, uint32_t flipMode,
                                                int64_t flipArg) = nullptr;
int32_t (*sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr)(uint32_t workload, uint32_t count,
                                                           void *dcbGpuAddrs[], uint32_t *dcbSizesInBytes,
                                                           void *ccbGpuAddrs[], uint32_t *ccbSizesInBytes,
                                                           uint32_t videoOutHandle, uint32_t displayBufferIndex,
                                                           uint32_t flipMode, int64_t flipArg) = nullptr;

int32_t (*sceAudioOutOpenPtr)(OrbisUserServiceUserId userId, enum OrbisAudioOutPort type,
                              int32_t index, uint32_t len, uint32_t freq, uint32_t param) = nullptr;
int32_t (*sceAudioOutClosePtr)(int32_t handle) = nullptr;
int32_t (*sceAudioOutOutputPtr)(int32_t handle, const void *ptr) = nullptr;
int32_t (*sceAudioOutOutputsPtr)(OrbisAudioOutOutputParam *param, uint32_t num) = nullptr;

HOOK_INIT(sceVideoOutRegisterBuffersPtr);
HOOK_INIT(sceVideoOutSubmitFlipPtr);
HOOK_INIT(sceGnmSubmitAndFlipCommandBuffersPtr);
HOOK_INIT(sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr);
HOOK_INIT(sceAudioOutOpenPtr);
HOOK_INIT(sceAudioOutClosePtr);
HOOK_INIT(sceAudioOutOutputPtr);
HOOK_INIT(sceAudioOutOutputsPtr);

} // extern "C"

static VideoBufferInfo g_videoBuffers[MAX_TRACKED_BUFFERS];
static std::atomic<uint64_t> g_registerCalls{0};
static std::atomic<uint64_t> g_totalFlips{0};
static std::atomic<uint64_t> g_capturedFlips{0};
static std::atomic<uint64_t> g_lastCapturedPtsUs{0};
static std::atomic<int32_t>  g_lastBufferIndex{-1};
static std::atomic<uint64_t> g_lastBufferAddr{0};
static std::atomic<uint32_t> g_activeWidth{0};
static std::atomic<uint32_t> g_activeHeight{0};
static std::atomic<uint32_t> g_activePitch{0};
static std::atomic<uint32_t> g_activeFormat{0};
static std::atomic<uint32_t> g_activeTiling{0};

static AudioPortInfo g_audioPorts[MAX_AUDIO_PORTS];
static std::atomic<int32_t>  g_mainAudioHandle{-1};
static std::atomic<uint32_t> g_mainAudioGrain{0};
static std::atomic<uint32_t> g_mainAudioRate{0};
static std::atomic<uint32_t> g_mainAudioFormat{0};
static std::atomic<uint64_t> g_audioPackets{0};
static std::atomic<uint64_t> g_audioFrames{0};

static thread_local bool t_inFlipHook = false;

static std::atomic<ShmRingBuffer *> g_shm{nullptr};
static int32_t (*g_virtualQueryPtr)(const void *, int32_t, void *, uint64_t) = nullptr;

typedef struct {
    void    *start;
    void    *end;
    int64_t  offset;
    int32_t  protection;
    int32_t  memoryType;
    uint8_t  flags;
    char     name[31];
    uint8_t  pad[64];
} HookVqInfo;

void hook_set_shm(ShmRingBuffer *shm) {
    g_shm.store(shm, std::memory_order_release);
}

void hook_set_virtual_query(int32_t (*fn)(const void *, int32_t, void *, uint64_t)) {
    g_virtualQueryPtr = fn;
}

static bool is_range_cpu_readable(uint64_t addr, uint64_t len) {
    if (addr == 0 || len == 0) return false;
    if (!g_virtualQueryPtr) return true;

    uint64_t cur = addr;
    uint64_t end_addr = addr + len;
    if (end_addr < addr) return false;

    for (int i = 0; i < 8 && cur < end_addr; i++) {
        HookVqInfo info;
        memset(&info, 0, sizeof(info));
        int32_t ret = g_virtualQueryPtr((const void *)(uintptr_t)cur, 0, &info, 72);
        if (ret != 0) return false;
        if ((uint64_t)(uintptr_t)info.start > cur || (uint64_t)(uintptr_t)info.end <= cur) return false;
        if ((info.protection & 0x1) == 0) return false;
        cur = (uint64_t)(uintptr_t)info.end;
    }
    return cur >= end_addr;
}

static inline int16_t float_to_s16(float s) {
    if (s >= 1.0f) return 32767;
    if (s <= -1.0f) return -32768;
    return (int16_t)(s * 32767.0f);
}

static void record_video_flip(int32_t bufferIndex) {
    uint64_t pts_us = sceKernelGetProcessTime();
    g_totalFlips.fetch_add(1, std::memory_order_relaxed);

    // Throttle 60fps titles to 30fps (skip alternate flips if delta_us < 28000).
    uint64_t prev_us = g_lastCapturedPtsUs.load(std::memory_order_relaxed);
    if (prev_us != 0 && (pts_us - prev_us) < 28000ULL) {
        return;
    }

    if (!g_lastCapturedPtsUs.compare_exchange_strong(prev_us, pts_us, std::memory_order_acq_rel)) {
        return;
    }

    g_capturedFlips.fetch_add(1, std::memory_order_relaxed);
    if (bufferIndex < 0 || bufferIndex >= MAX_TRACKED_BUFFERS) {
        return;
    }

    g_lastBufferIndex.store(bufferIndex, std::memory_order_relaxed);
    uint64_t addr = g_videoBuffers[bufferIndex].addr.load(std::memory_order_acquire);
    g_lastBufferAddr.store(addr, std::memory_order_relaxed);

    ShmRingBuffer *shm = g_shm.load(std::memory_order_acquire);
    if (!shm_ring_is_active(shm) || addr == 0) {
        return;
    }

    uint32_t w      = g_videoBuffers[bufferIndex].width.load(std::memory_order_relaxed);
    uint32_t h      = g_videoBuffers[bufferIndex].height.load(std::memory_order_relaxed);
    uint32_t pitch  = g_videoBuffers[bufferIndex].pitch.load(std::memory_order_relaxed);
    uint32_t fmt    = g_videoBuffers[bufferIndex].format.load(std::memory_order_relaxed);
    uint32_t tmode  = g_videoBuffers[bufferIndex].tiling_mode.load(std::memory_order_relaxed);
    if (w == 0 || h == 0 || w > PS4REC_VIDEO_MAX_WIDTH || h > PS4REC_VIDEO_MAX_HEIGHT) return;

    uint32_t stride_px = (pitch >= w && pitch > 0) ? pitch : w;
    uint32_t eff_h = h;
    if (tmode == 0) {
        uint32_t macro_h = shm->is_neo_mode ? 128u : 64u;
        eff_h = ((h + macro_h - 1u) / macro_h) * macro_h;
    }
    uint64_t copy_bytes = (uint64_t)stride_px * eff_h * 4ULL;
    if (copy_bytes > PS4REC_VIDEO_SLOT_BYTES) {
        __atomic_fetch_add(&shm->dropped_frames, 1ULL, __ATOMIC_RELAXED);
        return;
    }

    if (!is_range_cpu_readable(addr, copy_bytes)) {
        return;
    }

    ShmVideoSlot *slot = shm_video_try_acquire_write(shm);
    if (!slot) {
        return;
    }

    slot->pts_us       = pts_us;
    slot->width        = w;
    slot->height       = h;
    slot->pitch        = stride_px;
    slot->tiling_mode  = tmode;
    slot->pixel_format = fmt;
    slot->data_bytes   = (uint32_t)copy_bytes;
    memcpy(slot->frame_data, (const void *)(uintptr_t)addr, (size_t)copy_bytes);
    shm_video_commit_write(shm);
}

static void record_audio_packet(int32_t handle, const void *ptr) {
    if (ptr == nullptr || handle < 0) return;

    uint32_t grain = 0;
    uint32_t fmt = 0;
    uint32_t rate = 0;
    bool is_main = false;

    for (int i = 0; i < MAX_AUDIO_PORTS; i++) {
        int32_t h = g_audioPorts[i].handle.load(std::memory_order_acquire);
        if (h == handle) {
            if (g_audioPorts[i].port_type.load(std::memory_order_relaxed) == ORBIS_AUDIO_OUT_PORT_TYPE_MAIN) {
                grain = g_audioPorts[i].grain.load(std::memory_order_relaxed);
                fmt   = g_audioPorts[i].param_format.load(std::memory_order_relaxed);
                is_main = true;
                rate = g_audioPorts[i].sample_rate.load(std::memory_order_relaxed);
            }
            break;
        }
    }
    if (!is_main) return;

    uint64_t pts_us = sceKernelGetProcessTime();
    g_audioPackets.fetch_add(1, std::memory_order_relaxed);
    g_audioFrames.fetch_add(grain, std::memory_order_relaxed);

    ShmRingBuffer *shm = g_shm.load(std::memory_order_acquire);
    if (!shm_ring_is_active(shm) || grain == 0) return;
    if (rate != 48000) {
        __atomic_fetch_add(&shm->dropped_audio, 1ULL, __ATOMIC_RELAXED);
        return;
    }

    uint32_t remaining = grain;
    uint32_t offset = 0;
    const uint32_t max_chunk = PS4REC_AUDIO_MAX_SAMPLES / 2u;

    while (remaining > 0) {
        uint32_t chunk = (remaining > max_chunk) ? max_chunk : remaining;
        int16_t tmp[PS4REC_AUDIO_MAX_SAMPLES];
        const int16_t *out_ptr = nullptr;

        if (fmt == ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO) {
            out_ptr = ((const int16_t *)ptr) + (offset * 2u);
        } else if (fmt == ORBIS_AUDIO_OUT_PARAM_FORMAT_FLOAT_STEREO) {
            const float *fsrc = ((const float *)ptr) + (offset * 2u);
            for (uint32_t i = 0; i < chunk * 2u; i++) {
                tmp[i] = float_to_s16(fsrc[i]);
            }
            out_ptr = tmp;
        } else if (fmt == ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_MONO) {
            const int16_t *ssrc = ((const int16_t *)ptr) + offset;
            for (uint32_t i = 0; i < chunk; i++) {
                tmp[i * 2u + 0] = ssrc[i];
                tmp[i * 2u + 1] = ssrc[i];
            }
            out_ptr = tmp;
        } else if (fmt == ORBIS_AUDIO_OUT_PARAM_FORMAT_FLOAT_MONO) {
            const float *fsrc = ((const float *)ptr) + offset;
            for (uint32_t i = 0; i < chunk; i++) {
                int16_t s = float_to_s16(fsrc[i]);
                tmp[i * 2u + 0] = s;
                tmp[i * 2u + 1] = s;
            }
            out_ptr = tmp;
        } else {
            break;
        }

        uint64_t chunk_pts_us = pts_us + ((uint64_t)offset * 1000000ULL) / 48000ULL;
        shm_audio_push(shm, chunk_pts_us, chunk, 2, out_ptr);
        offset += chunk;
        remaining -= chunk;
    }
}

void hook_get_diag_snapshot(HookDiagSnapshot *out) {
    out->register_calls    = g_registerCalls.load(std::memory_order_relaxed);
    out->total_flips       = g_totalFlips.load(std::memory_order_relaxed);
    out->captured_flips    = g_capturedFlips.load(std::memory_order_relaxed);
    out->last_flip_pts_us  = g_lastCapturedPtsUs.load(std::memory_order_relaxed);
    out->width             = g_activeWidth.load(std::memory_order_relaxed);
    out->height            = g_activeHeight.load(std::memory_order_relaxed);
    out->pitch             = g_activePitch.load(std::memory_order_relaxed);
    out->pixel_format      = g_activeFormat.load(std::memory_order_relaxed);
    out->tiling_mode       = g_activeTiling.load(std::memory_order_relaxed);
    out->last_buffer_addr  = g_lastBufferAddr.load(std::memory_order_relaxed);
    out->main_audio_handle = g_mainAudioHandle.load(std::memory_order_relaxed);
    out->audio_grain       = g_mainAudioGrain.load(std::memory_order_relaxed);
    out->audio_rate        = g_mainAudioRate.load(std::memory_order_relaxed);
    out->audio_format      = g_mainAudioFormat.load(std::memory_order_relaxed);
    out->audio_packets     = g_audioPackets.load(std::memory_order_relaxed);
    out->audio_frames      = g_audioFrames.load(std::memory_order_relaxed);
}

extern "C" {

int32_t sceVideoOutRegisterBuffersPtr_hook(int32_t handle, int32_t startIndex,
                                           void *const *addresses, int32_t bufferNum,
                                           const OrbisVideoOutBufferAttribute *attribute)
{
    g_registerCalls.fetch_add(1, std::memory_order_relaxed);
    if (addresses != nullptr && bufferNum > 0) {
        uint32_t w = attribute ? attribute->width : 0;
        uint32_t h = attribute ? attribute->height : 0;
        uint32_t pitch = attribute ? attribute->pixelPitch : 0;
        uint32_t fmt = attribute ? (uint32_t)attribute->format : 0;
        uint32_t tmode = attribute ? (uint32_t)attribute->tmode : 0;

        for (int32_t i = 0; i < bufferNum; i++) {
            int32_t slot = startIndex + i;
            if (slot >= 0 && slot < MAX_TRACKED_BUFFERS) {
                g_videoBuffers[slot].width.store(w, std::memory_order_relaxed);
                g_videoBuffers[slot].height.store(h, std::memory_order_relaxed);
                g_videoBuffers[slot].pitch.store(pitch, std::memory_order_relaxed);
                g_videoBuffers[slot].format.store(fmt, std::memory_order_relaxed);
                g_videoBuffers[slot].tiling_mode.store(tmode, std::memory_order_relaxed);
                g_videoBuffers[slot].addr.store((uint64_t)(uintptr_t)addresses[i], std::memory_order_release);
            }
        }
        if (attribute != nullptr) {
            g_activeWidth.store(w, std::memory_order_relaxed);
            g_activeHeight.store(h, std::memory_order_relaxed);
            g_activePitch.store(pitch, std::memory_order_relaxed);
            g_activeFormat.store(fmt, std::memory_order_relaxed);
            g_activeTiling.store(tmode, std::memory_order_relaxed);
        }
    }

    return HOOK_CONTINUE(sceVideoOutRegisterBuffersPtr,
                         int32_t (*)(int32_t, int32_t, void *const *, int32_t, const OrbisVideoOutBufferAttribute *),
                         handle, startIndex, addresses, bufferNum, attribute);
}

int32_t sceVideoOutSubmitFlipPtr_hook(int32_t handle, int32_t bufferIndex,
                                      int32_t flipMode, int64_t flipArg)
{
    bool entered = !t_inFlipHook;
    if (entered) {
        t_inFlipHook = true;
        record_video_flip(bufferIndex);
    }

    int32_t rc = HOOK_CONTINUE(sceVideoOutSubmitFlipPtr,
                               int32_t (*)(int32_t, int32_t, int32_t, int64_t),
                               handle, bufferIndex, flipMode, flipArg);
    if (entered) t_inFlipHook = false;
    return rc;
}

int32_t sceGnmSubmitAndFlipCommandBuffersPtr_hook(uint32_t count, void *dcbGpuAddrs[],
                                                  uint32_t *dcbSizesInBytes, void *ccbGpuAddrs[],
                                                  uint32_t *ccbSizesInBytes, uint32_t videoOutHandle,
                                                  uint32_t displayBufferIndex, uint32_t flipMode,
                                                  int64_t flipArg)
{
    bool entered = !t_inFlipHook;
    if (entered) {
        t_inFlipHook = true;
        record_video_flip((int32_t)displayBufferIndex);
    }

    int32_t rc = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffersPtr,
                               int32_t (*)(uint32_t, void **, uint32_t *, void **, uint32_t *, uint32_t, uint32_t, uint32_t, int64_t),
                               count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes,
                               videoOutHandle, displayBufferIndex, flipMode, flipArg);
    if (entered) t_inFlipHook = false;
    return rc;
}

int32_t sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr_hook(uint32_t workload, uint32_t count,
                                                             void *dcbGpuAddrs[], uint32_t *dcbSizesInBytes,
                                                             void *ccbGpuAddrs[], uint32_t *ccbSizesInBytes,
                                                             uint32_t videoOutHandle, uint32_t displayBufferIndex,
                                                             uint32_t flipMode, int64_t flipArg)
{
    bool entered = !t_inFlipHook;
    if (entered) {
        t_inFlipHook = true;
        record_video_flip((int32_t)displayBufferIndex);
    }

    int32_t rc = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr,
                               int32_t (*)(uint32_t, uint32_t, void **, uint32_t *, void **, uint32_t *, uint32_t, uint32_t, uint32_t, int64_t),
                               workload, count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes,
                               videoOutHandle, displayBufferIndex, flipMode, flipArg);
    if (entered) t_inFlipHook = false;
    return rc;
}

int32_t sceAudioOutOpenPtr_hook(OrbisUserServiceUserId userId, enum OrbisAudioOutPort type,
                                int32_t index, uint32_t len, uint32_t freq, uint32_t param)
{
    int32_t handle = HOOK_CONTINUE(sceAudioOutOpenPtr,
                                   int32_t (*)(OrbisUserServiceUserId, enum OrbisAudioOutPort, int32_t, uint32_t, uint32_t, uint32_t),
                                   userId, type, index, len, freq, param);
    if (handle >= 0) {
        for (int i = 0; i < MAX_AUDIO_PORTS; i++) {
            int32_t expected = -1;
            if (g_audioPorts[i].handle.compare_exchange_strong(expected, handle, std::memory_order_acq_rel)) {
                g_audioPorts[i].port_type.store((int32_t)type, std::memory_order_relaxed);
                g_audioPorts[i].grain.store(len, std::memory_order_relaxed);
                g_audioPorts[i].sample_rate.store(freq, std::memory_order_relaxed);
                g_audioPorts[i].param_format.store(param, std::memory_order_relaxed);
                break;
            }
        }
        if ((int32_t)type == ORBIS_AUDIO_OUT_PORT_TYPE_MAIN) {
            g_mainAudioHandle.store(handle, std::memory_order_relaxed);
            g_mainAudioGrain.store(len, std::memory_order_relaxed);
            g_mainAudioRate.store(freq, std::memory_order_relaxed);
            g_mainAudioFormat.store(param, std::memory_order_relaxed);
        }
    }
    return handle;
}

int32_t sceAudioOutClosePtr_hook(int32_t handle)
{
    for (int i = 0; i < MAX_AUDIO_PORTS; i++) {
        int32_t expected = handle;
        if (g_audioPorts[i].handle.compare_exchange_strong(expected, -1, std::memory_order_acq_rel)) {
            break;
        }
    }
    int32_t main_h = handle;
    g_mainAudioHandle.compare_exchange_strong(main_h, -1, std::memory_order_relaxed);

    return HOOK_CONTINUE(sceAudioOutClosePtr, int32_t (*)(int32_t), handle);
}

int32_t sceAudioOutOutputPtr_hook(int32_t handle, const void *ptr)
{
    record_audio_packet(handle, ptr);
    return HOOK_CONTINUE(sceAudioOutOutputPtr, int32_t (*)(int32_t, const void *), handle, ptr);
}

int32_t sceAudioOutOutputsPtr_hook(OrbisAudioOutOutputParam *param, uint32_t num)
{
    if (param != nullptr) {
        for (uint32_t i = 0; i < num; i++) {
            record_audio_packet(param[i].handle, param[i].pointer);
        }
    }
    return HOOK_CONTINUE(sceAudioOutOutputsPtr,
                         int32_t (*)(OrbisAudioOutOutputParam *, uint32_t),
                         param, num);
}

} // extern "C"
