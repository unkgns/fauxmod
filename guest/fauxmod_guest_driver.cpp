/* fauxmod_guest_driver.cpp - MIX_DIRECT output driver and WASI file callbacks.
 *
 * Registers an FMOD_OUTPUT_DESCRIPTION (MIX_DIRECT) driven on demand through
 * output_state->readfrommixer and an FMOD_System_SetFileSystem layer backed by
 * POSIX/WASI file descriptors across FMOD 1.10, 2.02, 2.03, and 2.04.
 *
 * SPDX-License-Identifier: Zlib
 */
#include <fmod.h>
#include <fmod_output.h>

#include <algorithm>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(FAUXMOD_GUEST_THREADS)
#include <pthread.h>
#endif

#include "../include/fauxmod_wire.h"

#ifndef F_CALL
#ifdef F_CALLBACK
#define F_CALL F_CALLBACK
#else
#define F_CALL
#endif
#endif

#ifndef F_CALLBACK
#define F_CALLBACK F_CALL
#endif

#define FAUXMOD_IMPORT(name, decl) \
    __attribute__((import_module("fauxmod"), import_name(name))) decl

extern "C" {
FAUXMOD_IMPORT("fauxmod_log",          void    fauxmod_log(const char *msg, int len));
FAUXMOD_IMPORT("fauxmod_audio_wait",   int32_t fauxmod_audio_wait(uint32_t max_frames));
FAUXMOD_IMPORT("fauxmod_audio_submit", int32_t fauxmod_audio_submit(const void *pcm, uint32_t bytes));
}

namespace {

void drv_logf(const char *fmt, ...) {
    char buf[256];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n > 0) fauxmod_log(buf, std::min(n, 255));
}

/* ------------------------------------------------------------------ */
/* WASI POSIX file callbacks                                          */
/* ------------------------------------------------------------------ */

FMOD_RESULT F_CALLBACK guest_fs_open(const char *name, unsigned int *filesize,
                                     void **handle, void *) {
    if (!name || !filesize || !handle) return FMOD_ERR_INVALID_PARAM;

    *handle   = nullptr;
    *filesize = 0;

    int fd = open(name, O_RDONLY);
    if (fd < 0) return FMOD_ERR_FILE_NOTFOUND;

    struct stat st {};
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        close(fd);
        return FMOD_ERR_FILE_BAD;
    }

    *filesize = static_cast<unsigned int>(st.st_size);
    *handle   = reinterpret_cast<void *>(static_cast<uintptr_t>(fd + 1));
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK guest_fs_close(void *handle, void *) {
    if (!handle) return FMOD_ERR_INVALID_PARAM;

    int fd = static_cast<int>(reinterpret_cast<uintptr_t>(handle) - 1u);
    if (fd >= 0) close(fd);
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK guest_fs_read(void *handle, void *buffer,
                                     unsigned int sizebytes,
                                     unsigned int *bytesread, void *) {
    if (!handle || (!buffer && sizebytes > 0) || !bytesread)
        return FMOD_ERR_INVALID_PARAM;

    int fd = static_cast<int>(reinterpret_cast<uintptr_t>(handle) - 1u);
    unsigned int total = 0;

    while (total < sizebytes) {
        ssize_t got = read(fd, static_cast<uint8_t *>(buffer) + total,
                           sizebytes - total);
        if (got < 0) {
            if (errno == EINTR) continue;
            *bytesread = total;
            return FMOD_ERR_FILE_BAD;
        }
        if (got == 0) break;
        total += static_cast<unsigned int>(got);
    }

    *bytesread = total;
    return total < sizebytes ? FMOD_ERR_FILE_EOF : FMOD_OK;
}

FMOD_RESULT F_CALLBACK guest_fs_seek(void *handle, unsigned int pos, void *) {
    if (!handle) return FMOD_ERR_INVALID_PARAM;

    int fd = static_cast<int>(reinterpret_cast<uintptr_t>(handle) - 1u);
    if (lseek(fd, static_cast<off_t>(pos), SEEK_SET) < 0)
        return FMOD_ERR_FILE_COULDNOTSEEK;
    return FMOD_OK;
}

/* ------------------------------------------------------------------ */
/* MIX_DIRECT Custom Output Plugin                                    */
/* ------------------------------------------------------------------ */

FMOD_OUTPUT_DESCRIPTION g_out_desc{};
FMOD_OUTPUT_STATE      *g_out_state       = nullptr;
int                     g_drv_rate        = 48000;
int                     g_drv_channels    = 2;
int                     g_drv_wire_fmt    = FAUX_WIRE_PCM16;
uint32_t                g_drv_frame_bytes = 4;
bool                    g_drv_started     = false;

FMOD_SPEAKERMODE speakermode_for_channels(int ch) {
    switch (ch) {
    case 1:  return FMOD_SPEAKERMODE_MONO;
    case 2:  return FMOD_SPEAKERMODE_STEREO;
    case 4:  return FMOD_SPEAKERMODE_QUAD;
    case 5:  return FMOD_SPEAKERMODE_SURROUND;
    case 6:  return FMOD_SPEAKERMODE_5POINT1;
    case 8:  return FMOD_SPEAKERMODE_7POINT1;
    case 12: return FMOD_SPEAKERMODE_7POINT1POINT4;
    default: return FMOD_SPEAKERMODE_STEREO;
    }
}

FMOD_SOUND_FORMAT fmod_fmt_from_wire(int wf, uint32_t *sample_bytes) {
    switch (wf) {
    case FAUX_WIRE_PCM24:   *sample_bytes = 3; return FMOD_SOUND_FORMAT_PCM24;
    case FAUX_WIRE_PCM32:   *sample_bytes = 4; return FMOD_SOUND_FORMAT_PCM32;
    case FAUX_WIRE_FLOAT32: *sample_bytes = 4; return FMOD_SOUND_FORMAT_PCMFLOAT;
    case FAUX_WIRE_PCM16:
    default:                *sample_bytes = 2; return FMOD_SOUND_FORMAT_PCM16;
    }
}

FMOD_RESULT F_CALL drv_getnumdrivers(FMOD_OUTPUT_STATE *, int *num) {
    if (num) *num = 1;
    return FMOD_OK;
}

FMOD_RESULT F_CALL drv_getdriverinfo(FMOD_OUTPUT_STATE *, int,
                                     char *name, int namelen,
                                     FMOD_GUID *guid, int *systemrate,
                                     FMOD_SPEAKERMODE *speakermode,
                                     int *speakermodechannels) {
    if (name && namelen > 0) {
        strncpy(name, "fauxmod direct pull", static_cast<size_t>(namelen) - 1);
        name[namelen - 1] = '\0';
    }
    if (guid)                *guid                = {};
    if (systemrate)          *systemrate          = g_drv_rate;
    if (speakermode)         *speakermode         = speakermode_for_channels(g_drv_channels);
    if (speakermodechannels) *speakermodechannels = g_drv_channels;
    return FMOD_OK;
}

FMOD_RESULT drv_init_common(FMOD_OUTPUT_STATE *st, int *outputrate,
                            FMOD_SPEAKERMODE *speakermode,
                            int *speakermodechannels,
                            FMOD_SOUND_FORMAT *outputformat) {
    uint32_t sb = 2;
    g_out_state = st;

    if (outputrate)          *outputrate          = g_drv_rate;
    if (speakermode)         *speakermode         = speakermode_for_channels(g_drv_channels);
    if (speakermodechannels) *speakermodechannels = g_drv_channels;
    if (outputformat)        *outputformat        = fmod_fmt_from_wire(g_drv_wire_fmt, &sb);

    g_drv_frame_bytes = static_cast<uint32_t>(g_drv_channels) * sb;
    return FMOD_OK;
}

#if FMOD_VERSION >= 0x00020203
FMOD_RESULT F_CALL drv_init(FMOD_OUTPUT_STATE *st, int, FMOD_INITFLAGS,
                            int *outputrate, FMOD_SPEAKERMODE *speakermode,
                            int *speakermodechannels,
                            FMOD_SOUND_FORMAT *outputformat,
                            int, int *, int *, void *) {
    return drv_init_common(st, outputrate, speakermode, speakermodechannels, outputformat);
}
#else
FMOD_RESULT F_CALL drv_init(FMOD_OUTPUT_STATE *st, int, FMOD_INITFLAGS,
                            int *outputrate, FMOD_SPEAKERMODE *speakermode,
                            int *speakermodechannels,
                            FMOD_SOUND_FORMAT *outputformat,
                            int, int, void *) {
    return drv_init_common(st, outputrate, speakermode, speakermodechannels, outputformat);
}
#endif

FMOD_RESULT F_CALL drv_start(FMOD_OUTPUT_STATE *) {
    __atomic_store_n(&g_drv_started, true, __ATOMIC_RELEASE);
    return FMOD_OK;
}

FMOD_RESULT F_CALL drv_stop(FMOD_OUTPUT_STATE *) {
    __atomic_store_n(&g_drv_started, false, __ATOMIC_RELEASE);
    return FMOD_OK;
}

FMOD_RESULT F_CALL drv_close(FMOD_OUTPUT_STATE *) {
    __atomic_store_n(&g_drv_started, false, __ATOMIC_RELEASE);
    g_out_state = nullptr;
    return FMOD_OK;
}

#if defined(FAUXMOD_GUEST_THREADS)
pthread_t g_mixer_thread{};
bool      g_mixer_thread_live = false;
uint32_t  g_mixer_max_frames  = 1024;

void *guest_mixer_thread_fn(void *) {
    uint32_t cap_frames  = g_mixer_max_frames > 0 ? g_mixer_max_frames : 1024;
    uint32_t frame_bytes = g_drv_frame_bytes > 0 ? g_drv_frame_bytes : 4u;
    uint32_t buf_bytes   = cap_frames * frame_bytes;

    void *buf = malloc(buf_bytes);
    if (!buf) return nullptr;

    for (;;) {
        int32_t want = fauxmod_audio_wait(cap_frames);
        if (want <= 0) break;
        uint32_t fb = g_drv_frame_bytes > 0 ? g_drv_frame_bytes : frame_bytes;
        uint32_t max_fit = buf_bytes / fb;
        if (max_fit == 0) break;
        uint32_t frames = std::min({ static_cast<uint32_t>(want), cap_frames, max_fit });

        FMOD_OUTPUT_STATE *st = g_out_state;
        if (__atomic_load_n(&g_drv_started, __ATOMIC_ACQUIRE) && st &&
            st->readfrommixer) {
            if (st->readfrommixer(st, buf, frames) == FMOD_OK) {
                fauxmod_audio_submit(buf, frames * fb);
            }
        }
    }

    free(buf);
    return nullptr;
}
#endif

} // namespace

extern "C" {

/* Installs WASI file callbacks + MIX_DIRECT output plugin before System::Init */
FMOD_RESULT faux_guest_drv_prepare(FMOD_SYSTEM *core, int32_t rate,
                                   int32_t channels, int32_t wire_fmt,
                                   uint32_t dsp_buf_len, int32_t dsp_num_bufs) {
    unsigned int plug_handle = 0;

    uint32_t sb = 2;
    g_drv_rate     = rate > 0 ? rate : 48000;
    g_drv_channels = channels > 0 ? channels : 2;
    g_drv_wire_fmt = wire_fmt;
    (void)fmod_fmt_from_wire(g_drv_wire_fmt, &sb);
    g_drv_frame_bytes = static_cast<uint32_t>(g_drv_channels) * sb;

    FMOD_RESULT r = FMOD_System_SetFileSystem(
        core, guest_fs_open, guest_fs_close, guest_fs_read, guest_fs_seek,
        nullptr, nullptr, -1);
    if (r != FMOD_OK) drv_logf("SetFileSystem returned %d", static_cast<int>(r));

    if (dsp_buf_len >= 64 && dsp_buf_len <= 8192) {
        FMOD_System_SetDSPBufferSize(core, dsp_buf_len,
                                     dsp_num_bufs > 0 ? dsp_num_bufs : 4);
    }
    FMOD_System_SetSoftwareFormat(core, g_drv_rate,
                                  speakermode_for_channels(g_drv_channels), 0);

    g_out_desc = {};
    g_out_desc.apiversion    = FMOD_OUTPUT_PLUGIN_VERSION;
    g_out_desc.name          = "fauxmod_direct_pull";
    g_out_desc.version       = 1;
#if FMOD_VERSION >= 0x00020000
    g_out_desc.method        = FMOD_OUTPUT_METHOD_MIX_DIRECT;
#else
    g_out_desc.polling       = 0;
#endif
    g_out_desc.getnumdrivers = drv_getnumdrivers;
    g_out_desc.getdriverinfo = drv_getdriverinfo;
    g_out_desc.init          = drv_init;
    g_out_desc.start         = drv_start;
    g_out_desc.stop          = drv_stop;
    g_out_desc.close         = drv_close;

    r = FMOD_System_RegisterOutput(core, &g_out_desc, &plug_handle);
    if (r != FMOD_OK) {
        drv_logf("RegisterOutput failed -> %d", static_cast<int>(r));
        return r;
    }

    r = FMOD_System_SetOutputByPlugin(core, plug_handle);
    if (r != FMOD_OK) {
        drv_logf("SetOutputByPlugin(%u) failed -> %d", plug_handle, static_cast<int>(r));
        return r;
    }
    return FMOD_OK;
}

/* Single-block pull for single-threaded Guests (or synchronous testing) */
FMOD_RESULT faux_guest_drv_mix(void *dst_pcm, uint32_t frames) {
    FMOD_OUTPUT_STATE *st = g_out_state;
    if (!dst_pcm || frames == 0) return FMOD_ERR_INVALID_PARAM;

    if (!__atomic_load_n(&g_drv_started, __ATOMIC_ACQUIRE) || !st ||
        !st->readfrommixer) {
        memset(dst_pcm, 0, static_cast<size_t>(frames) * g_drv_frame_bytes);
        return FMOD_OK;
    }
    return st->readfrommixer(st, dst_pcm, frames);
}

/* Dedicated Guest Mixer pthread (for 203t / 204t wasi-threads) */
#if defined(FAUXMOD_GUEST_THREADS)
int32_t faux_guest_drv_start_thread(uint32_t max_frames) {
    if (g_mixer_thread_live) return 0;
    g_mixer_max_frames = max_frames >= 64 ? max_frames : 1024;

    if (pthread_create(&g_mixer_thread, nullptr, guest_mixer_thread_fn, nullptr) != 0) {
        drv_logf("failed to spawn guest mixer pthread");
        return -1;
    }
    g_mixer_thread_live = true;
    return 0;
}

void faux_guest_drv_stop_thread(void) {
    if (!g_mixer_thread_live) return;
    pthread_join(g_mixer_thread, nullptr);
    g_mixer_thread_live = false;
}
#else
int32_t faux_guest_drv_start_thread(uint32_t) { return -1; }
void faux_guest_drv_stop_thread(void) {}
#endif

} // extern "C"
