#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <orbis/libkernel.h>
#include <orbis/_types/errors.h>

#include "shm_ring.h"
#include "mkv_muxer.h"
#include "video_encoder.h"
#include "audio_encoder.h"

#define CONFIG_PATH         "/data/ps4rec.ini"
#define USB_ROOT            "/mnt/usb0"
#define CAPTURE_BASE        USB_ROOT "/capture"
#define DAEMON_LOG_PATH     USB_ROOT "/daemon.log"
#define FALLBACK_LOG_PATH   "/data/ps4rec_daemon.log"
#define OS_CORE_MASK        0xC0ULL /* Cores 6 & 7 */

#define REC_VIDEO_WIDTH     1920u
#define REC_VIDEO_HEIGHT    1080u
#define REC_VIDEO_FPS       30u
#define REC_VIDEO_BITRATE   10000u /* 10 Mbps */
#define REC_VIDEO_GOP       60u    /* IDR keyframe every 2 seconds */

typedef struct DaemonCtx {
    ShmRingBuffer *shm;
    int32_t        shm_fd;
    int            result;
    int32_t        log_fd;
    int32_t        data_log_fd;
    RecorderConfig config;
    AudioEncoder  *audio;
    uint64_t       video_frames_muxed;
} DaemonCtx;

static int g_stop_requested;

static const char *kernel_status(int32_t rc) {
    switch ((uint32_t)rc) {
        case 0: return "OK";
        case ORBIS_KERNEL_ERROR_EPERM: return "EPERM";
        case ORBIS_KERNEL_ERROR_ENOENT: return "ENOENT";
        case ORBIS_KERNEL_ERROR_EACCES: return "EACCES";
        case ORBIS_KERNEL_ERROR_EEXIST: return "EEXIST";
        case ORBIS_KERNEL_ERROR_EIO: return "EIO";
        case ORBIS_KERNEL_ERROR_ENOMEM: return "ENOMEM";
        case ORBIS_KERNEL_ERROR_ENOTDIR: return "ENOTDIR";
        case ORBIS_KERNEL_ERROR_ENODEV: return "ENODEV";
        case ORBIS_KERNEL_ERROR_EROFS: return "EROFS";
        case ORBIS_KERNEL_ERROR_ENOSPC: return "ENOSPC";
        case ORBIS_KERNEL_ERROR_EINVAL: return "EINVAL";
        case ORBIS_KERNEL_ERROR_EMFILE: return "EMFILE";
        default: return "unknown";
    }
}

static void daemon_log(DaemonCtx *ctx, const char *msg, size_t len) {
    if (len == 0) return;
    sceKernelDebugOutText(0, msg);
    if (ctx->data_log_fd < 0) {
        ctx->data_log_fd = sceKernelOpen(FALLBACK_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0777);
    }
    if (ctx->data_log_fd >= 0) {
        sceKernelWrite(ctx->data_log_fd, msg, len);
    }
    if (ctx->log_fd >= 0) {
        sceKernelWrite(ctx->log_fd, msg, len);
    }
}

static void daemon_logf(DaemonCtx *ctx, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) daemon_log(ctx, buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}

static void open_usb_log(DaemonCtx *ctx) {
    ctx->log_fd = sceKernelOpen(DAEMON_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0777);
    if (ctx->log_fd < 0) {
        OrbisKernelStat st;
        int32_t rc = sceKernelStat(USB_ROOT, &st);
        daemon_logf(ctx, "[daemon] stat " USB_ROOT "=0x%08x (%s), open " DAEMON_LOG_PATH "=0x%08x (%s)\n",
                    (unsigned)rc, kernel_status(rc), (unsigned)ctx->log_fd, kernel_status(ctx->log_fd));
    }
}

static const char *read_config(RecorderConfig *config) {
    char buffer[4097] = {0};
    int fd = sceKernelOpen(CONFIG_PATH, O_RDONLY, 0);
    if (fd < 0 && (uint32_t)fd != ORBIS_KERNEL_ERROR_ENOENT) return "Cannot open " CONFIG_PATH;
    if (fd >= 0) {
        size_t used = 0;
        while (used < sizeof(buffer)) {
            ssize_t got = (ssize_t)sceKernelRead(fd, buffer + used, sizeof(buffer) - used);
            if (got < 0) {
                sceKernelClose(fd);
                return "Cannot read " CONFIG_PATH;
            }
            if (!got) break;
            used += (size_t)got;
        }
        sceKernelClose(fd);
        if (used == sizeof(buffer) || memchr(buffer, 0, used)) return "Invalid or oversized " CONFIG_PATH;
    }
    const char *error = recorder_config_parse(config, buffer);
    return error ? error : recorder_config_check(config);
}

static void pin_current_thread_os_cores(DaemonCtx *ctx) {
    typedef int32_t (*scePthreadSetaffinityFn)(OrbisPthread, uint64_t);
    scePthreadSetaffinityFn set_aff = (scePthreadSetaffinityFn)(void *)scePthreadSetaffinity;
    int32_t rc = set_aff(scePthreadSelf(), OS_CORE_MASK);
    if (rc) daemon_logf(ctx, "[daemon] affinity 0xC0 unavailable 0x%08x (%s), continuing on assigned cores\n",
                        (unsigned)rc, kernel_status(rc));
}

static int map_ring(DaemonCtx *ctx, int fd) {
    if (fd < 0) return -1;
    ctx->shm_fd = fd;
    if (ftruncate(ctx->shm_fd, (off_t)sizeof(ShmRingBuffer)) != 0) {
        daemon_logf(ctx, "[daemon] ftruncate failed errno=%d\n", errno);
        if (fd > STDERR_FILENO) close(fd);
        ctx->shm_fd = -1;
        return -1;
    }

    void *ptr = mmap(NULL, sizeof(ShmRingBuffer), PROT_READ | PROT_WRITE, MAP_SHARED, ctx->shm_fd, 0);
    if (ptr == MAP_FAILED || ptr == NULL) {
        daemon_logf(ctx, "[daemon] mmap failed errno=%d\n", errno);
        close(ctx->shm_fd);
        ctx->shm_fd = -1;
        return -1;
    }

    ctx->shm = (ShmRingBuffer *)ptr;
    return 0;
}

static int32_t create_and_map_shm(DaemonCtx *ctx) {
    daemon_logf(ctx, "[daemon] mapping shm size=%zu bytes\n", sizeof(ShmRingBuffer));
    if (map_ring(ctx, shm_open(PS4REC_SHM_NAME, O_CREAT | O_RDWR, 0777)) != 0) {
        daemon_logf(ctx, "[daemon] falling back to %s\n", PS4REC_SHM_FILE);
        int fd = sceKernelOpen(PS4REC_SHM_FILE, O_CREAT | O_RDWR, 0777);
        if (map_ring(ctx, fd) != 0) return -1;
    }

    __atomic_store_n(&ctx->shm->magic, 0u, __ATOMIC_RELEASE);
    ctx->shm->version        = PS4REC_SHM_VERSION;
    ctx->shm->t0_us          = 0ULL;
    ctx->shm->dropped_frames = 0ULL;
    ctx->shm->dropped_audio  = 0ULL;
    __atomic_store_n(&ctx->shm->video_write_idx, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&ctx->shm->video_read_idx,  0u, __ATOMIC_RELAXED);
    __atomic_store_n(&ctx->shm->audio_write_idx, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&ctx->shm->audio_read_idx,  0u, __ATOMIC_RELAXED);
    __atomic_store_n(&ctx->shm->state, PS4REC_STATE_IDLE, __ATOMIC_RELEASE);
    __atomic_store_n(&ctx->shm->magic, PS4REC_SHM_MAGIC, __ATOMIC_RELEASE);
    daemon_logf(ctx, "[daemon] shm ready at %p\n", (void *)ctx->shm);
    return 0;
}

static int drain_audio_up_to(DaemonCtx *ctx, MkvMuxer *muxer, uint64_t *t0_us, uint64_t limit_pts_us, int max_pkts) {
    for (int i = 0; i < max_pkts; i++) {
        const ShmAudioSlot *as = shm_audio_try_peek_read(ctx->shm);
        if (!as) break;
        if (limit_pts_us != UINT64_MAX && as->pts_us > limit_pts_us) break;

        if (*t0_us == 0) {
            *t0_us = as->pts_us;
            ctx->shm->t0_us = *t0_us;
        }
        uint64_t pts_us = as->pts_us >= *t0_us ? as->pts_us - *t0_us : 0;
        if (as->channels != 2 || audio_encoder_push(ctx->audio, muxer, pts_us, as->pcm, as->num_frames))
            return -1;
        shm_audio_release_read(ctx->shm);
    }
    return 0;
}

static void log_open_error(DaemonCtx *ctx, const char *path, int rc, const MkvMuxer *muxer) {
    if (rc == MKV_OPEN_FILE || rc == MKV_FILE_EXISTS) {
        daemon_logf(ctx, "[daemon] ERROR: sceKernelOpen(%s, exclusive) failed 0x%08x (%s)\n",
                    path, (unsigned)muxer->open_error, kernel_status(muxer->open_error));
    } else {
        const char *stage = rc == MKV_OPEN_BUFFER ? "write buffer allocation" :
                            rc == MKV_OPEN_HEADERS ? "Matroska headers" : "configuration";
        daemon_logf(ctx, "[daemon] ERROR: mkv_muxer_open(%s) failed at %s rc=%d\n", path, stage, rc);
    }
}

static void *worker_thread(void *arg) {
    DaemonCtx *ctx = (DaemonCtx *)arg;
    pin_current_thread_os_cores(ctx);

    const char *video_failure = NULL;
    VideoPipeline *vp = video_pipeline_create(REC_VIDEO_WIDTH, REC_VIDEO_HEIGHT,
                                              REC_VIDEO_FPS, REC_VIDEO_BITRATE,
                                              REC_VIDEO_GOP, &video_failure);
    if (!vp) {
        daemon_logf(ctx, "[daemon] ERROR: video_pipeline_create failed at %s\n", video_failure);
        return NULL;
    }

    const uint8_t *sps = NULL, *pps = NULL;
    size_t sps_size = 0, pps_size = 0;
    video_pipeline_get_headers(vp, &sps, &sps_size, &pps, &pps_size);

    MkvConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.video.enabled     = true;
    cfg.video.width       = REC_VIDEO_WIDTH;
    cfg.video.height      = REC_VIDEO_HEIGHT;
    cfg.video.fps         = REC_VIDEO_FPS;
    cfg.video.sps         = sps;
    cfg.video.sps_size    = sps_size;
    cfg.video.pps         = pps;
    cfg.video.pps_size    = pps_size;

    const char *error = audio_encoder_open(&ctx->audio, &ctx->config, &cfg.audio);
    if (error) {
        daemon_logf(ctx, "[daemon] ERROR: %s\n", error);
        video_pipeline_destroy(vp);
        return NULL;
    }

    MkvMuxer muxer;
    char path[64] = CAPTURE_BASE ".mkv";
    cfg.exclusive_create = true;
    int mkv_rc = mkv_muxer_open(&muxer, path, &cfg);
    // Allow a newly connected USB drive to finish mounting on the worker thread.
    for (unsigned i = 0; i < 8 && mkv_rc == MKV_OPEN_FILE &&
         (uint32_t)muxer.open_error == ORBIS_KERNEL_ERROR_ENOENT &&
         !__atomic_load_n(&g_stop_requested, __ATOMIC_ACQUIRE); ++i) {
        sceKernelUsleep(250000);
        mkv_rc = mkv_muxer_open(&muxer, path, &cfg);
    }
    if (ctx->log_fd < 0) open_usb_log(ctx);
    for (unsigned i = 1; mkv_rc == MKV_FILE_EXISTS && i <= 9999; ++i) {
        snprintf(path, sizeof(path), CAPTURE_BASE "_%04u.mkv", i);
        mkv_rc = mkv_muxer_open(&muxer, path, &cfg);
    }
    if (mkv_rc != 0) {
        log_open_error(ctx, path, mkv_rc, &muxer);
        audio_encoder_close(ctx->audio);
        video_pipeline_destroy(vp);
        return NULL;
    }

    daemon_logf(ctx, "[daemon] recording 1080p30 AVC (software minih264) + 48kHz %s to %s\n",
                cfg.audio.codec == MKV_AUDIO_AAC ? "Sony AAC-LC" : "LPCM", path);

    uint64_t t0_us = 0;
    uint64_t last_flush_us = sceKernelGetProcessTime();
    uint64_t last_stat_us  = last_flush_us;

    __atomic_store_n(&ctx->shm->state, PS4REC_STATE_RECORDING, __ATOMIC_RELEASE);
    for (;;) {
        if (__atomic_load_n(&g_stop_requested, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&ctx->shm->state, PS4REC_STATE_STOPPING, __ATOMIC_RELEASE);
        }
        bool stopping = __atomic_load_n(&ctx->shm->state, __ATOMIC_ACQUIRE) == PS4REC_STATE_STOPPING;
        bool did_work = false;

        const ShmVideoSlot *vs = shm_video_try_peek_read(ctx->shm);
        if (vs) {
            did_work = true;

            if (t0_us == 0) {
                const ShmAudioSlot *as = shm_audio_try_peek_read(ctx->shm);
                t0_us = (as && as->pts_us < vs->pts_us) ? as->pts_us : vs->pts_us;
                ctx->shm->t0_us = t0_us;
            }
            if (drain_audio_up_to(ctx, &muxer, &t0_us, vs->pts_us, PS4REC_AUDIO_SLOTS) != 0) break;

            const uint8_t *annexb = NULL;
            size_t annexb_size = 0;
            bool is_keyframe = false;
            int enc_rc = video_pipeline_encode_frame(
                vp,
                vs->frame_data, vs->data_bytes,
                vs->width, vs->height, vs->pitch,
                vs->tiling_mode, vs->pixel_format,
                ctx->shm->is_neo_mode != 0u,
                &annexb, &annexb_size, &is_keyframe);

            uint64_t v_pts_us = vs->pts_us;
            shm_video_release_read(ctx->shm);

            if (enc_rc == 0 && annexb && annexb_size > 0) {
                int64_t v_pts_ms = (v_pts_us >= t0_us) ? (int64_t)((v_pts_us - t0_us) / 1000ULL) : 0;
                if (mkv_muxer_write_video_annexb(&muxer, v_pts_ms, is_keyframe, annexb, annexb_size) != 0) break;
                ctx->video_frames_muxed++;
            } else {
                __atomic_fetch_add(&ctx->shm->dropped_frames, 1ULL, __ATOMIC_RELAXED);
            }
        } else {
            uint32_t aw = __atomic_load_n(&ctx->shm->audio_write_idx, __ATOMIC_ACQUIRE);
            uint32_t ar = __atomic_load_n(&ctx->shm->audio_read_idx,  __ATOMIC_RELAXED);
            if ((uint32_t)(aw - ar) >= 8u || (stopping && aw != ar)) {
                if (drain_audio_up_to(ctx, &muxer, &t0_us, UINT64_MAX, 32) != 0) break;
                did_work = true;
            }
        }

        if (stopping && !did_work) {
            ctx->result = audio_encoder_finish(ctx->audio, &muxer) != 0;
            break;
        }

        uint64_t now_us = sceKernelGetProcessTime();
        if ((now_us - last_flush_us) >= 1000000ULL) {
            if (mkv_muxer_flush(&muxer) != 0) break;
            last_flush_us = now_us;
        }
        if ((now_us - last_stat_us) >= 5000000ULL) {
            daemon_logf(ctx, "[daemon] vid=%llu aud=%llu drop_v=%llu drop_a=%llu bytes=%llu\n",
                        (unsigned long long)ctx->video_frames_muxed,
                        (unsigned long long)muxer.audio_packets,
                        (unsigned long long)__atomic_load_n(&ctx->shm->dropped_frames, __ATOMIC_RELAXED),
                        (unsigned long long)__atomic_load_n(&ctx->shm->dropped_audio, __ATOMIC_RELAXED),
                        (unsigned long long)muxer.bytes_written);
            last_stat_us = now_us;
        }

        if (!did_work) {
            sceKernelUsleep(1000);
        }
    }

    __atomic_store_n(&ctx->shm->state, PS4REC_STATE_IDLE, __ATOMIC_RELEASE);
    if (audio_encoder_close(ctx->audio) != 0) ctx->result = 1;
    if (mkv_muxer_close(&muxer) != 0) ctx->result = 1;
    daemon_logf(ctx, "[daemon] %s %s (%llu bytes) vid=%llu aud=%llu drop_v=%llu drop_a=%llu\n",
                ctx->result ? "encoding or output failed for" : "closed", path,
                (unsigned long long)muxer.bytes_written, (unsigned long long)ctx->video_frames_muxed,
                (unsigned long long)muxer.audio_packets,
                (unsigned long long)__atomic_load_n(&ctx->shm->dropped_frames, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&ctx->shm->dropped_audio, __ATOMIC_RELAXED));
    video_pipeline_destroy(vp);
    return NULL;
}

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    DaemonCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.result = 1;
    ctx.shm_fd      = -1;
    ctx.log_fd      = -1;
    ctx.data_log_fd = -1;

    open_usb_log(&ctx);
    daemon_logf(&ctx, "[daemon] main() entered pid=%d\n", getpid());

    OrbisKernelSwVersion sw = { .Size = sizeof(sw) };
    if (sceKernelGetSystemSwVersion(&sw) == 0) daemon_logf(&ctx, "[daemon] system software 0x%08x\n", sw.Version);
    const char *error = read_config(&ctx.config);
    if (error) {
        daemon_logf(&ctx, "[daemon] ERROR: %s\n", error);
        if (ctx.log_fd >= 0) sceKernelClose(ctx.log_fd);
        if (ctx.data_log_fd >= 0) sceKernelClose(ctx.data_log_fd);
        return 1;
    }
    if (create_and_map_shm(&ctx) != 0) {
        daemon_logf(&ctx, "[daemon] ERROR: create_and_map_shm failed\n");
        if (ctx.log_fd >= 0) sceKernelClose(ctx.log_fd);
        if (ctx.data_log_fd >= 0) sceKernelClose(ctx.data_log_fd);
        return 1;
    }

    OrbisPthreadAttr attr;
    OrbisPthread thread = 0;
    bool use_attr = (scePthreadAttrInit(&attr) == 0);
    if (use_attr) {
        scePthreadAttrSetaffinity(&attr, OS_CORE_MASK);
    }

    if (scePthreadCreate(&thread, use_attr ? &attr : NULL, worker_thread, &ctx, "ps4rec_muxer") != 0) {
        if (scePthreadCreate(&thread, NULL, worker_thread, &ctx, "ps4rec_muxer") != 0) {
            daemon_logf(&ctx, "[daemon] ERROR: scePthreadCreate failed\n");
            if (use_attr) scePthreadAttrDestroy(&attr);
            munmap(ctx.shm, sizeof(ShmRingBuffer));
            close(ctx.shm_fd);
            if (ctx.log_fd >= 0) sceKernelClose(ctx.log_fd);
            if (ctx.data_log_fd >= 0) sceKernelClose(ctx.data_log_fd);
            return 1;
        }
    }
    if (use_attr) scePthreadAttrDestroy(&attr);

    scePthreadJoin(thread, NULL);

    munmap(ctx.shm, sizeof(ShmRingBuffer));
    close(ctx.shm_fd);
    if (ctx.log_fd >= 0) sceKernelClose(ctx.log_fd);
    if (ctx.data_log_fd >= 0) sceKernelClose(ctx.data_log_fd);
    return ctx.result;
}


static OrbisPthread g_daemon_main_thread = 0;

static void *daemon_entry_thread(void *arg) {
    (void)arg;
    main(0, NULL);
    return NULL;
}

__attribute__((visibility("default"))) int32_t plugin_load(int32_t argc, const char *argv[]) {
    (void)argc; (void)argv;
    if (g_daemon_main_thread == 0) {
        __atomic_store_n(&g_stop_requested, 0, __ATOMIC_RELEASE);
        return scePthreadCreate(&g_daemon_main_thread, NULL, daemon_entry_thread, NULL, "ps4rec_daemon");
    }
    return 0;
}

__attribute__((visibility("default"))) int32_t plugin_unload(int32_t argc, const char *argv[]) {
    (void)argc; (void)argv;
    if (g_daemon_main_thread != 0) {
        __atomic_store_n(&g_stop_requested, 1, __ATOMIC_RELEASE);
        int rc = scePthreadJoin(g_daemon_main_thread, NULL);
        if (rc != 0) return rc;
        g_daemon_main_thread = 0;
    }
    return 0;
}

__attribute__((weak, visibility("hidden"))) int32_t module_start(size_t argc, const void *args) {
    (void)argc; (void)args;
    return plugin_load(0, NULL);
}

__attribute__((weak, visibility("hidden"))) int32_t module_stop(size_t argc, const void *args) {
    (void)argc; (void)args;
    return plugin_unload(0, NULL);
}
