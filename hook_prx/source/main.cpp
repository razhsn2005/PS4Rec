#include "hook_common.h"

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

extern "C" {
HOOK_ATTR_PUBLIC const char *g_pluginName    = "usb_recorder_hook";
HOOK_ATTR_PUBLIC const char *g_pluginDesc    = "Low-overhead gameplay recorder hook PRX";
HOOK_ATTR_PUBLIC const char *g_pluginAuth    = "PS4Rec";
HOOK_ATTR_PUBLIC uint32_t    g_pluginVersion = 0x00010000;
}

static std::atomic<bool> g_initialized{false};
static std::atomic<bool> g_stopRequested{false};
static OrbisPthread      g_diagThread = 0;
static std::atomic<bool> g_diagThreadStarted{false};
static int32_t           g_shmFd = -1;
static ShmRingBuffer    *g_shmPtr = nullptr;
static int32_t (*g_isNeoModePtr)(void) = nullptr;

static bool attach_ring(int32_t fd) {
    if (fd < 0) return false;

    struct stat info = {};
    if (fstat(fd, &info) != 0 || info.st_size < (off_t)sizeof(ShmRingBuffer)) {
        if (fd > STDERR_FILENO) close(fd);
        return false;
    }

    void *ptr = mmap(nullptr, sizeof(ShmRingBuffer), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED || ptr == nullptr) {
        close(fd);
        return false;
    }

    ShmRingBuffer *shm = (ShmRingBuffer *)ptr;
    if (!shm_ring_is_active(shm) || shm->version != PS4REC_SHM_VERSION) {
        munmap(ptr, sizeof(ShmRingBuffer));
        close(fd);
        return false;
    }

    if (g_isNeoModePtr) {
        shm->is_neo_mode = (g_isNeoModePtr() == 1) ? 1u : 0u;
    }
    g_shmFd  = fd;
    g_shmPtr = shm;
    hook_set_shm(shm);
    return true;
}

static bool try_attach_shm(void) {
    if (g_shmPtr != nullptr) return shm_ring_is_active(g_shmPtr);
    return attach_ring(shm_open(PS4REC_SHM_NAME, O_RDWR, 0777)) ||
           attach_ring(sceKernelOpen(PS4REC_SHM_FILE, O_RDWR, 0));
}

static bool g_hookedRegBuffers   = false;
static bool g_hookedSubmitFlip   = false;
static bool g_hookedGnmFlip      = false;
static bool g_hookedGnmWorkload  = false;
static bool g_hookedAudioOpen    = false;
static bool g_hookedAudioClose   = false;
static bool g_hookedAudioOutput  = false;
static bool g_hookedAudioOutputs = false;

static bool try_install_hook(Detour *detour, void *target, void *hook_fn) {
    if (!target || *((const uint8_t *)target) == 0xE9) {
        return false;
    }
    Detour_Construct(detour, DetourMode_x64);
    return Detour_DetourFunction(detour, (uint64_t)(uintptr_t)target, hook_fn) != nullptr;
}

static void write_log_line(int32_t *fd, const char *line, size_t len) {
    if (*fd < 0) {
        *fd = sceKernelOpen("/data/recorder.log", O_WRONLY | O_CREAT | O_APPEND, 0777);
    }
    if (*fd >= 0 && len > 0) {
        sceKernelWrite(*fd, line, len);
    }
}

static void *diag_log_thread(void *arg) {
    (void)arg;
    int32_t log_fd = -1;
    HookDiagSnapshot prev = {};
    hook_get_diag_snapshot(&prev);

    {
        struct proc_info pi = {};
        sys_sdk_proc_info(&pi);
        char hdr[256];
        int n = snprintf(hdr, sizeof(hdr),
                         "[usb_recorder_hook] started pid=%d title=%.15s name=%.39s hooks(reg=%d flip=%d gnm=%d wl=%d aopen=%d aout=%d aouts=%d)\n",
                         pi.pid, pi.titleid, pi.name,
                         (int)g_hookedRegBuffers, (int)g_hookedSubmitFlip,
                         (int)g_hookedGnmFlip, (int)g_hookedGnmWorkload,
                         (int)g_hookedAudioOpen, (int)g_hookedAudioOutput,
                         (int)g_hookedAudioOutputs);
        if (n > 0) write_log_line(&log_fd, hdr, (size_t)n);
    }

    while (!g_stopRequested.load(std::memory_order_acquire)) {
        sceKernelUsleep(1000000);
        if (g_stopRequested.load(std::memory_order_acquire)) break;

        bool shm_ok = try_attach_shm();
        HookDiagSnapshot cur = {};
        hook_get_diag_snapshot(&cur);

        uint64_t flips_fps = cur.total_flips - prev.total_flips;
        uint64_t cap_fps   = cur.captured_flips - prev.captured_flips;
        uint64_t aud_pps   = cur.audio_packets - prev.audio_packets;
        uint64_t aud_fps   = cur.audio_frames - prev.audio_frames;
        uint64_t now_us    = sceKernelGetProcessTime();

        char line[352];
        int n = snprintf(line, sizeof(line),
                         "t=%lluus shm=%d res=%ux%u pitch=%u fmt=0x%08x tiling=%u flips_fps=%llu cap_fps=%llu reg=%llu aud_h=%d aud_fmt=%u aud_grain=%u aud_rate=%u aud_pkts=%llu aud_frames=%llu\n",
                         (unsigned long long)now_us, (int)shm_ok,
                         cur.width, cur.height, cur.pitch, cur.pixel_format, cur.tiling_mode,
                         (unsigned long long)flips_fps, (unsigned long long)cap_fps,
                         (unsigned long long)cur.register_calls,
                         cur.main_audio_handle, cur.audio_format, cur.audio_grain, cur.audio_rate,
                         (unsigned long long)aud_pps, (unsigned long long)aud_fps);
        if (n > 0) {
            write_log_line(&log_fd, line, (size_t)n);
        }
        prev = cur;
    }

    if (log_fd >= 0) {
        sceKernelClose(log_fd);
    }
    return nullptr;
}

static int32_t init_plugin_once(void) {
    if (g_initialized.exchange(true, std::memory_order_acq_rel)) {
        return 0;
    }
    g_stopRequested.store(false, std::memory_order_release);

    int32_t hKernel   = 0;
    int32_t hVideoOut = 0;
    int32_t hGnm      = 0;
    int32_t hAudioOut = 0;

    sys_dynlib_load_prx("libkernel.sprx", &hKernel);
    if (hKernel != 0) {
        int32_t (*vq_fn)(const void *, int32_t, void *, uint64_t) = nullptr;
        sys_dynlib_dlsym(hKernel, "sceKernelVirtualQuery", (void **)&vq_fn);
        sys_dynlib_dlsym(hKernel, "sceKernelIsNeoMode", (void **)&g_isNeoModePtr);
        hook_set_virtual_query(vq_fn);
    }
    try_attach_shm();

    sys_dynlib_load_prx("libSceVideoOut.sprx", &hVideoOut);
    sys_dynlib_load_prx("libSceGnmDriver.sprx", &hGnm);
    if (hGnm == 0) {
        sys_dynlib_load_prx("libSceGnmDriverForNeoMode.sprx", &hGnm);
    }
    sys_dynlib_load_prx("libSceAudioOut.sprx", &hAudioOut);

    if (hVideoOut != 0) {
        sys_dynlib_dlsym(hVideoOut, "sceVideoOutRegisterBuffers", (void **)&sceVideoOutRegisterBuffersPtr);
        sys_dynlib_dlsym(hVideoOut, "sceVideoOutSubmitFlip", (void **)&sceVideoOutSubmitFlipPtr);
        g_hookedRegBuffers = try_install_hook(&Detour_sceVideoOutRegisterBuffersPtr,
                                              (void *)sceVideoOutRegisterBuffersPtr,
                                              (void *)sceVideoOutRegisterBuffersPtr_hook);
        g_hookedSubmitFlip = try_install_hook(&Detour_sceVideoOutSubmitFlipPtr,
                                              (void *)sceVideoOutSubmitFlipPtr,
                                              (void *)sceVideoOutSubmitFlipPtr_hook);
    }

    if (hGnm != 0) {
        sys_dynlib_dlsym(hGnm, "sceGnmSubmitAndFlipCommandBuffers", (void **)&sceGnmSubmitAndFlipCommandBuffersPtr);
        sys_dynlib_dlsym(hGnm, "sceGnmSubmitAndFlipCommandBuffersForWorkload", (void **)&sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr);
        g_hookedGnmFlip = try_install_hook(&Detour_sceGnmSubmitAndFlipCommandBuffersPtr,
                                           (void *)sceGnmSubmitAndFlipCommandBuffersPtr,
                                           (void *)sceGnmSubmitAndFlipCommandBuffersPtr_hook);
        g_hookedGnmWorkload = try_install_hook(&Detour_sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr,
                                               (void *)sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr,
                                               (void *)sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr_hook);
    }

    if (hAudioOut != 0) {
        sys_dynlib_dlsym(hAudioOut, "sceAudioOutOpen", (void **)&sceAudioOutOpenPtr);
        sys_dynlib_dlsym(hAudioOut, "sceAudioOutClose", (void **)&sceAudioOutClosePtr);
        sys_dynlib_dlsym(hAudioOut, "sceAudioOutOutput", (void **)&sceAudioOutOutputPtr);
        sys_dynlib_dlsym(hAudioOut, "sceAudioOutOutputs", (void **)&sceAudioOutOutputsPtr);

        g_hookedAudioOpen = try_install_hook(&Detour_sceAudioOutOpenPtr,
                                             (void *)sceAudioOutOpenPtr,
                                             (void *)sceAudioOutOpenPtr_hook);
        g_hookedAudioClose = try_install_hook(&Detour_sceAudioOutClosePtr,
                                              (void *)sceAudioOutClosePtr,
                                              (void *)sceAudioOutClosePtr_hook);
        g_hookedAudioOutput = try_install_hook(&Detour_sceAudioOutOutputPtr,
                                               (void *)sceAudioOutOutputPtr,
                                               (void *)sceAudioOutOutputPtr_hook);
        g_hookedAudioOutputs = try_install_hook(&Detour_sceAudioOutOutputsPtr,
                                                (void *)sceAudioOutOutputsPtr,
                                                (void *)sceAudioOutOutputsPtr_hook);
    }

    if (scePthreadCreate(&g_diagThread, nullptr, diag_log_thread, nullptr, "ps4rec_diag") == 0) {
        g_diagThreadStarted.store(true, std::memory_order_release);
    }
    return 0;
}

static int32_t fini_plugin_once(void) {
    if (!g_initialized.exchange(false, std::memory_order_acq_rel)) {
        return 0;
    }

    g_stopRequested.store(true, std::memory_order_release);
    if (g_diagThreadStarted.exchange(false, std::memory_order_acq_rel)) {
        scePthreadJoin(g_diagThread, nullptr);
    }

    hook_set_shm(nullptr);
    if (g_shmPtr != nullptr) {
        munmap(g_shmPtr, sizeof(ShmRingBuffer));
        g_shmPtr = nullptr;
    }
    if (g_shmFd >= 0) {
        close(g_shmFd);
        g_shmFd = -1;
    }

    if (g_hookedRegBuffers)   UNHOOK(sceVideoOutRegisterBuffersPtr);
    if (g_hookedSubmitFlip)   UNHOOK(sceVideoOutSubmitFlipPtr);
    if (g_hookedGnmFlip)      UNHOOK(sceGnmSubmitAndFlipCommandBuffersPtr);
    if (g_hookedGnmWorkload)  UNHOOK(sceGnmSubmitAndFlipCommandBuffersForWorkloadPtr);
    if (g_hookedAudioOpen)    UNHOOK(sceAudioOutOpenPtr);
    if (g_hookedAudioClose)   UNHOOK(sceAudioOutClosePtr);
    if (g_hookedAudioOutput)  UNHOOK(sceAudioOutOutputPtr);
    if (g_hookedAudioOutputs) UNHOOK(sceAudioOutOutputsPtr);
    return 0;
}

extern "C" {
__attribute__((visibility("hidden"), noinline, used)) int32_t plugin_load_impl(int32_t argc, const char *argv[]) {
    (void)argc; (void)argv;
    return init_plugin_once();
}

__attribute__((visibility("hidden"), noinline, used)) int32_t plugin_unload_impl(int32_t argc, const char *argv[]) {
    (void)argc; (void)argv;
    return fini_plugin_once();
}
}

DEFINE_ALIGNED_ENTRY(plugin_load, plugin_load_impl)
DEFINE_ALIGNED_ENTRY(plugin_unload, plugin_unload_impl)

extern "C" {
HOOK_ATTR_HIDDEN int32_t module_start(size_t argc, const void *args) {
    (void)argc; (void)args;
    return init_plugin_once();
}

HOOK_ATTR_HIDDEN int32_t module_stop(size_t argc, const void *args) {
    (void)argc; (void)args;
    return fini_plugin_once();
}
}

