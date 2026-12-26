/* audio_puller.cpp - demand-driven PCM ring and host output plugin driver.
 *
 * Implements a single-clock demand-driven audio pipeline:
 *   - Host output plugins (MIX_DIRECT FMOD_OUTPUT_DESCRIPTION) drain g_ring in
 *     readfrommixer and signal g_demand_cv directly.
 *   - Custom push sinks (fauxmod_sink) or headless capture pace on demand.
 *   - Threaded Guests (203t/204t) run a dedicated Guest pthread calling
 *     fauxmod_audio_wait / fauxmod_audio_submit outside g_api_lock.
 *   - Single-threaded Guests (110s/202s) use a lightweight Host puller pthread
 *     that yields whenever g_api_lock is held by the caller or bank loader.
 *
 * SPDX-License-Identifier: MIT
 */
#include "core_internal.hpp"

#include <algorithm>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace faux {

namespace {

constexpr int kMaxOutputPlugins = 8;

Mutex g_ring_lock(false);
CondVar g_demand_cv;

uint8_t* g_ring      = nullptr;
uint32_t g_ring_cap  = 0;
uint32_t g_ring_head = 0;
uint32_t g_ring_tail = 0;
uint32_t g_ring_used = 0;

uint64_t g_pcm_bytes_out     = 0;
uint64_t g_pcm_bytes_dropped = 0;
uint64_t g_mixed_frames      = 0;
#ifdef FAUXMOD_DIAG
uint64_t g_pcm_underrun_bytes = 0;
#endif

fauxmod_sink* g_sink    = nullptr;
int g_sink_high_water   = 0;
int g_sink_rate         = 48000;
int g_sink_channels     = 2;
int g_sink_wire_fmt     = FAUX_WIRE_PCM16;
uint32_t g_frame_bytes  = 4;
uint32_t g_block_frames = 1024;

/* Optional canonical RIFF/WAVE capture (FAUXMOD_PCM_CAPTURE=/path/out.wav) */
FILE* g_capture         = nullptr;
uint64_t g_capture_data = 0;

/* Host output plugin registry */
FMOD_OUTPUT_DESCRIPTION g_output_plugins[kMaxOutputPlugins] {};
int g_output_plugin_count           = 0;
unsigned int g_active_output_plugin = 0; /* 1-based */
int g_selected_driver               = 0;
FMOD_OUTPUT_STATE g_output_state {};
bool g_output_plugin_opened = false;
bool g_sink_is_open         = false;

/* Puller state */
bool g_puller_running  = false;
bool g_puller_threaded = false;
pthread_t g_host_puller_th {};
bool g_host_puller_live    = false;
double g_headless_epoch    = 0.0;
uint64_t g_headless_frames = 0;

uint32_t SampleBytes(int wire_fmt)
{
    switch (wire_fmt) {
    case FAUX_WIRE_PCM24:   return 3;
    case FAUX_WIRE_PCM32:
    case FAUX_WIRE_FLOAT32: return 4;
    case FAUX_WIRE_PCM16:
    default:                return 2;
    }
}

void CaptureWriteU32(uint32_t v) { fwrite(&v, 1, 4, g_capture); }
void CaptureWriteU16(uint16_t v) { fwrite(&v, 1, 2, g_capture); }

void CaptureOpenLocked(int rate, int channels, int wire_fmt)
{
    const char* path = getenv("FAUXMOD_PCM_CAPTURE");
    if (!path || !path[0]) return;
    if (g_capture) {
        uint32_t d = static_cast<uint32_t>(g_capture_data);
        fseek(g_capture, 4, SEEK_SET);
        CaptureWriteU32(36u + d);
        fseek(g_capture, 40, SEEK_SET);
        CaptureWriteU32(d);
        fclose(g_capture);
        g_capture = nullptr;
    }
    g_capture = fopen(path, "wb");
    if (!g_capture) {
        Log(kLogError, "cannot open PCM capture '%s'", path);
        return;
    }
    g_capture_data = 0;
    uint32_t sb    = SampleBytes(wire_fmt);
    fwrite("RIFF\0\0\0\0WAVEfmt ", 1, 16, g_capture);
    CaptureWriteU32(16);
    CaptureWriteU16(wire_fmt == FAUX_WIRE_FLOAT32 ? 3 : 1);
    CaptureWriteU16(static_cast<uint16_t>(channels));
    CaptureWriteU32(static_cast<uint32_t>(rate));
    CaptureWriteU32(static_cast<uint32_t>(rate * channels) * sb);
    CaptureWriteU16(static_cast<uint16_t>(channels * sb));
    CaptureWriteU16(static_cast<uint16_t>(sb * 8u));
    fwrite("data\0\0\0\0", 1, 8, g_capture);
    Log(kLogInfo, "PCM capture -> %s (%d Hz, %d ch, fmt %d)", path, rate, channels,
        wire_fmt);
}

void CaptureClose()
{
    LockGuard lk(g_ring_lock);
    if (!g_capture) return;
    uint32_t d = static_cast<uint32_t>(g_capture_data);
    fseek(g_capture, 4, SEEK_SET);
    CaptureWriteU32(36u + d);
    fseek(g_capture, 40, SEEK_SET);
    CaptureWriteU32(d);
    fclose(g_capture);
    g_capture = nullptr;
}

#ifndef F_CALL
#ifdef F_CALLBACK
#define F_CALL F_CALLBACK
#else
#define F_CALL
#endif
#endif

FMOD_RESULT F_CALL
HostPluginReadFromMixer(FMOD_OUTPUT_STATE* state, void* buffer, unsigned int length)
{
    UNUSED(state);
    uint8_t* dst  = static_cast<uint8_t*>(buffer);
    uint32_t fb   = g_frame_bytes > 0 ? g_frame_bytes : 4u;
    uint32_t want = length * fb;
    uint32_t got  = 0;
    if (!dst || want == 0) return FMOD_OK;

    {
        LockGuard lk(g_ring_lock);
        while (got < want && g_ring && g_ring_used > 0) {
            uint32_t avail = std::min(g_ring_cap - g_ring_tail, g_ring_used);
            uint32_t chunk = std::min(avail, want - got);
            memcpy(dst + got, g_ring + g_ring_tail, chunk);
            g_ring_tail  = (g_ring_tail + chunk) % g_ring_cap;
            g_ring_used -= chunk;
            got         += chunk;
        }
#ifdef FAUXMOD_DIAG
        if (got < want) g_pcm_underrun_bytes += (want - got);
#endif
        g_demand_cv.notify_all();
    }

    if (got < want) {
        memset(dst + got, 0, want - got);
    }
    return FMOD_OK;
}

void F_CALL HostPluginLog(
    FMOD_DEBUG_FLAGS level, const char* file, int line, const char* function,
    const char* string, ...
)
{
    UNUSED(level, file, line);
    char buf[512];
    va_list ap;

    va_start(ap, string);
    vsnprintf(buf, sizeof(buf), string ? string : "", ap);
    va_end(ap);

    size_t len = strlen(buf);
    if (len > 0 && buf[len - 1] == '\n') buf[len - 1] = '\0';
    Log(kLogInfo, "output plugin (%s): %s", function ? function : "?", buf);
}

void* F_CALL
HostPluginAlloc(unsigned int size, unsigned int align, const char* file, int line)
{
    UNUSED(align, file, line);
    return calloc(1, size ? size : 1);
}

void F_CALL HostPluginFree(void* ptr, const char* file, int line)
{
    UNUSED(file, line);
    free(ptr);
}

void InitOutputStateCallbacks()
{
    g_output_state.readfrommixer = HostPluginReadFromMixer;
    g_output_state.alloc         = HostPluginAlloc;
    g_output_state.free          = HostPluginFree;
    g_output_state.log           = HostPluginLog;
}

uint32_t TargetBufferedBytesLocked()
{
    uint32_t block_bytes = g_block_frames * g_frame_bytes;
    if (block_bytes == 0) block_bytes = 4096;
    uint32_t target = g_sink_high_water > 0 ? static_cast<uint32_t>(g_sink_high_water)
                                            : block_bytes * 4u;
    if (target < block_bytes * 2u) target = block_bytes * 2u;
    if (g_ring_cap > block_bytes && target > g_ring_cap - block_bytes) {
        target = g_ring_cap - block_bytes;
    }
    return target;
}

void* HostPullerMain(void* arg)
{
    UNUSED(arg);
    PinMixerThread();
    uint32_t cap_frames  = 1024u;
    uint32_t frame_bytes = 4u;
    {
        LockGuard lk(g_ring_lock);
        if (g_block_frames > 0) cap_frames = g_block_frames;
        if (g_frame_bytes > 0) frame_bytes = g_frame_bytes;
    }
    uint32_t cap_bytes = cap_frames * frame_bytes;
    uint8_t* host_buf  = static_cast<uint8_t*>(malloc(cap_bytes));
    if (!host_buf) return nullptr;

    for (;;) {
        int32_t want = AudioWaitForDemand(cap_frames);
        if (want <= 0) break;
        if (static_cast<uint32_t>(want) > cap_frames)
            want = static_cast<int32_t>(cap_frames);

        /* Never block behind a long bank load or System::Release; yield and
         * re-check demand/stop so DeactivateSystemAudio cannot deadlock. */
        if (!TryAcquireApiLock()) {
            SleepMs(1);
            continue;
        }
        uint32_t fb      = g_frame_bytes > 0 ? g_frame_bytes : frame_bytes;
        uint32_t max_fit = cap_bytes / fb;
        if (max_fit == 0) {
            ReleaseApiLock();
            break;
        }
        if (static_cast<uint32_t>(want) > max_fit) {
            want = static_cast<int32_t>(max_fit);
        }
        uint32_t saved         = ScratchGetCursor();
        uint32_t bytes         = static_cast<uint32_t>(want) * fb;
        bool from_heap         = false;
        GuestPtr<uint8_t> gbuf = ScratchBumpAlloc(bytes, from_heap);
        int32_t mr             = FMOD_ERR_INTERNAL;
        bool ok                = false;
        if (gbuf) {
            mr = wire::Driver_Mix(gbuf, static_cast<uint32_t>(want));
            if (mr == FMOD_OK) {
                ok = CopyOut(host_buf, gbuf, bytes);
            }
            if (from_heap) ScratchHeapFree(gbuf);
        }
        ScratchSetCursor(saved);
        ReleaseApiLock();

        if (ok) {
            AudioPushPcm(host_buf, bytes);
        } else {
            SleepMs(2);
        }
    }

    free(host_buf);
    return nullptr;
}

} // namespace

void AudioResetRing(
    uint32_t ring_bytes, fauxmod_sink* custom_sink, int sink_high_water_bytes
)
{
    AudioStopPulling();
    AudioCloseSink();

    LockGuard lk(g_ring_lock);
    free(g_ring);
    g_ring_cap  = ring_bytes > 0 ? ring_bytes : (64u * 1024u);
    g_ring      = static_cast<uint8_t*>(calloc(1, g_ring_cap));
    g_ring_head = g_ring_tail = g_ring_used = 0;
    g_pcm_bytes_out                         = 0;
    g_pcm_bytes_dropped                     = 0;
    g_mixed_frames                          = 0;
#ifdef FAUXMOD_DIAG
    g_pcm_underrun_bytes                    = 0;
#endif
    g_sink                                  = custom_sink;
    g_sink_high_water                       = sink_high_water_bytes;
    g_output_plugin_count                   = 0;
    g_active_output_plugin                  = 0;
    g_selected_driver                       = 0;
    g_output_plugin_opened                  = false;
    g_sink_is_open                          = false;
}

void AudioClearOutputPlugins()
{
    LockGuard lk(g_ring_lock);
    g_output_plugin_count  = 0;
    g_active_output_plugin = 0;
    g_selected_driver      = 0;
}

void ClearActiveHostOutputPlugin()
{
    LockGuard lk(g_ring_lock);
    g_active_output_plugin = 0;
}

int AudioOpenSink(
    int* rate, int* channels, int* wire_format, int dsp_buf_len, int dsp_num_bufs
)
{
    if (g_sink) {
        if (!g_sink->open) return -1;
        if (g_sink->open(
                g_sink->user, rate, channels, wire_format, dsp_buf_len, dsp_num_bufs
            ) != 0) {
            Log(kLogError, "PCM sink '%s' failed to open (%d Hz, %d ch, fmt %d)",
                g_sink->name ? g_sink->name : "?", *rate, *channels, *wire_format);
            return -1;
        }
        LockGuard lk(g_ring_lock);
        g_sink_rate     = *rate > 0 ? *rate : 48000;
        g_sink_channels = *channels > 0 ? *channels : 2;
        g_sink_wire_fmt = *wire_format;
        g_frame_bytes =
            static_cast<uint32_t>(g_sink_channels) * SampleBytes(g_sink_wire_fmt);
        CaptureOpenLocked(g_sink_rate, g_sink_channels, g_sink_wire_fmt);
        g_sink_is_open = true;
        Log(kLogInfo, "PCM sink '%s' open: %d Hz, %d ch, fmt %d",
            g_sink->name ? g_sink->name : "?", g_sink_rate, g_sink_channels,
            g_sink_wire_fmt);
        return 0;
    }

    if (g_active_output_plugin > 0) {
        FMOD_OUTPUT_DESCRIPTION* desc = &g_output_plugins[g_active_output_plugin - 1];
        FMOD_SPEAKERMODE speakermode  = FMOD_SPEAKERMODE_STEREO;
        FMOD_SOUND_FORMAT fmod_fmt    = FMOD_SOUND_FORMAT_PCM16;
        int numbuffers                = dsp_num_bufs > 0 ? dsp_num_bufs : 4;
        int addbuffers                = 0;

        switch (*channels) {
        case 1:  speakermode = FMOD_SPEAKERMODE_MONO; break;
        case 2:  speakermode = FMOD_SPEAKERMODE_STEREO; break;
        case 4:  speakermode = FMOD_SPEAKERMODE_QUAD; break;
        case 5:  speakermode = FMOD_SPEAKERMODE_SURROUND; break;
        case 6:  speakermode = FMOD_SPEAKERMODE_5POINT1; break;
        case 8:  speakermode = FMOD_SPEAKERMODE_7POINT1; break;
        case 12: speakermode = FMOD_SPEAKERMODE_7POINT1POINT4; break;
        default: speakermode = FMOD_SPEAKERMODE_STEREO; break;
        }
        switch (*wire_format) {
        case FAUX_WIRE_PCM24:   fmod_fmt = FMOD_SOUND_FORMAT_PCM24; break;
        case FAUX_WIRE_PCM32:   fmod_fmt = FMOD_SOUND_FORMAT_PCM32; break;
        case FAUX_WIRE_FLOAT32: fmod_fmt = FMOD_SOUND_FORMAT_PCMFLOAT; break;
        default:                fmod_fmt = FMOD_SOUND_FORMAT_PCM16; break;
        }

        g_output_state = {};
        InitOutputStateCallbacks();
        if (!desc->init) return -1;

        FMOD_RESULT r = desc->init(
            &g_output_state,
            g_selected_driver,
            FMOD_INIT_NORMAL,
            rate,
            &speakermode,
            channels,
            &fmod_fmt,
            dsp_buf_len > 0 ? dsp_buf_len : 1024,
#if FMOD_VERSION >= 0x00020203
            &numbuffers,
            &addbuffers,
#else
            numbuffers,
#endif
            nullptr
        );
        UNUSED(addbuffers);
        if (r != FMOD_OK) {
            Log(kLogError, "output plugin '%s' init failed: %d",
                desc->name ? desc->name : "?", static_cast<int>(r));
            return -1;
        }
        switch (fmod_fmt) {
        case FMOD_SOUND_FORMAT_PCM16:    *wire_format = FAUX_WIRE_PCM16; break;
        case FMOD_SOUND_FORMAT_PCM24:    *wire_format = FAUX_WIRE_PCM24; break;
        case FMOD_SOUND_FORMAT_PCM32:    *wire_format = FAUX_WIRE_PCM32; break;
        case FMOD_SOUND_FORMAT_PCMFLOAT: *wire_format = FAUX_WIRE_FLOAT32; break;
        default:                         break;
        }
        {
            LockGuard lk(g_ring_lock);
            g_sink_rate     = *rate > 0 ? *rate : 48000;
            g_sink_channels = *channels > 0 ? *channels : 2;
            g_sink_wire_fmt = *wire_format;
            g_frame_bytes =
                static_cast<uint32_t>(g_sink_channels) * SampleBytes(g_sink_wire_fmt);
            CaptureOpenLocked(g_sink_rate, g_sink_channels, g_sink_wire_fmt);
            g_output_plugin_opened = true;
            g_sink_is_open         = true;
        }
        if (desc->start) {
            FMOD_RESULT sr = desc->start(&g_output_state);
            if (sr != FMOD_OK) {
                Log(kLogWarn, "output plugin '%s' start returned %d",
                    desc->name ? desc->name : "?", static_cast<int>(sr));
            }
        }
        Log(kLogInfo, "output plugin '%s' open: %d Hz, %d ch, fmt %d (block %d frames)",
            desc->name ? desc->name : "?", g_sink_rate, g_sink_channels, g_sink_wire_fmt,
            dsp_buf_len);
        return 0;
    }

    {
        LockGuard lk(g_ring_lock);
        g_sink_rate     = *rate > 0 ? *rate : 48000;
        g_sink_channels = *channels > 0 ? *channels : 2;
        g_sink_wire_fmt = *wire_format;
        g_frame_bytes =
            static_cast<uint32_t>(g_sink_channels) * SampleBytes(g_sink_wire_fmt);
        CaptureOpenLocked(g_sink_rate, g_sink_channels, g_sink_wire_fmt);
    }
    Log(kLogWarn, "no PCM sink configured: pacing headless at %d Hz", g_sink_rate);
    return 0;
}

void AudioCloseSink()
{
    if (!g_sink_is_open) {
        CaptureClose();
        return;
    }
    g_sink_is_open = false;

    if (g_output_plugin_opened) {
        FMOD_OUTPUT_DESCRIPTION* desc = g_active_output_plugin > 0
                                          ? &g_output_plugins[g_active_output_plugin - 1]
                                          : nullptr;
        int waited_ms                 = 0;
        while (waited_ms < 250) {
            uint32_t rem = 0;
            {
                LockGuard lk(g_ring_lock);
                rem = g_ring_used;
            }
            if (rem == 0) break;
            SleepMs(5);
            waited_ms += 5;
        }
        if (desc && desc->stop) desc->stop(&g_output_state);
        if (desc && desc->close) desc->close(&g_output_state);
        g_output_plugin_opened = false;
        CaptureClose();
        return;
    }

    if (g_sink && g_sink->push) {
        AudioDrainToSink();
    }
    if (g_sink && g_sink->close) {
        g_sink->close(g_sink->user);
    }
    CaptureClose();
}

void AudioStartPulling(bool guest_threaded, uint32_t block_frames)
{
    AudioStopPulling();
    {
        LockGuard lk(g_ring_lock);
        g_block_frames    = block_frames >= 64 ? block_frames : 1024u;
        g_puller_threaded = guest_threaded;
        g_puller_running  = true;
        g_headless_epoch  = NowMs();
        g_headless_frames = 0;
    }
    if (!guest_threaded) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 2 * 1024 * 1024);
        if (pthread_create(&g_host_puller_th, &attr, HostPullerMain, nullptr) == 0) {
            g_host_puller_live = true;
        } else {
            Log(kLogError, "failed to create host audio puller thread");
            LockGuard lk(g_ring_lock);
            g_puller_running = false;
        }
        pthread_attr_destroy(&attr);
    }
}

void AudioStopPulling()
{
    {
        LockGuard lk(g_ring_lock);
        g_puller_running = false;
        g_demand_cv.notify_all();
    }
    if (g_host_puller_live) {
        pthread_join(g_host_puller_th, nullptr);
        g_host_puller_live = false;
    }
}

int32_t AudioWaitForDemand(uint32_t max_frames)
{
    PinMixerThread();
    uint32_t want_frames = g_block_frames > 0 ? g_block_frames : 512u;
    if (max_frames > 0 && want_frames > max_frames) want_frames = max_frames;

    LockGuard lk(g_ring_lock);
    for (;;) {
        if (!g_puller_running) return 0;

        uint32_t block_bytes  = want_frames * g_frame_bytes;
        uint32_t target_bytes = TargetBufferedBytesLocked();

        if (g_output_plugin_opened) {
            /* Pull-mode host output plugin: pure DAC demand */
            if (g_ring && g_ring_used + block_bytes <= target_bytes &&
                g_ring_cap - g_ring_used >= block_bytes) {
                return static_cast<int32_t>(want_frames);
            }
            g_demand_cv.wait_for_ms(g_ring_lock, 10);
            continue;
        }

        if (g_sink && g_sink->queued_bytes) {
            /* Paced custom sink */
            int queued = g_sink->queued_bytes(g_sink->user);
            uint32_t total =
                g_ring_used + (queued > 0 ? static_cast<uint32_t>(queued) : 0u);
            if (total + block_bytes <= target_bytes) {
                return static_cast<int32_t>(want_frames);
            }
            g_demand_cv.wait_for_ms(g_ring_lock, 4);
            continue;
        }

        /* Headless or unpaced test sink: monotonic rate-limiter */
        int rate   = g_sink_rate > 0 ? g_sink_rate : 48000;
        double now = NowMs();
        if (g_headless_epoch <= 0.0) g_headless_epoch = now;
        uint64_t due = static_cast<uint64_t>(
            (now - g_headless_epoch) * static_cast<double>(rate) / 1000.0
        );
        if (due > g_headless_frames + 8192u) {
            due              = g_headless_frames + want_frames;
            g_headless_epoch = now - static_cast<double>(due) * 1000.0 / rate;
        }
        if (g_headless_frames + want_frames <= due) {
            g_headless_frames += want_frames;
            return static_cast<int32_t>(want_frames);
        }
        double rem_ms =
            static_cast<double>(g_headless_frames + want_frames - due) * 1000.0 / rate;
        uint32_t wait_ms = rem_ms >= 1.0 ? static_cast<uint32_t>(rem_ms) : 1u;
        if (wait_ms > 10u) wait_ms = 10u;
        g_demand_cv.wait_for_ms(g_ring_lock, wait_ms);
    }
}

uint32_t AudioPushPcm(const void* data, uint32_t bytes)
{
    if (!data || bytes == 0) return 0;
    uint32_t accepted = 0;

    {
        LockGuard lk(g_ring_lock);
        if (g_capture) {
            fwrite(data, 1, bytes, g_capture);
            g_capture_data += bytes;
        }
        uint32_t fb     = g_frame_bytes > 0 ? g_frame_bytes : 4u;
        g_mixed_frames += bytes / fb;

        if (!g_output_plugin_opened && !g_sink) {
            /* Headless: account bytes and discard immediately */
            g_pcm_bytes_out += bytes;
            return bytes;
        }
        if (!g_ring || g_ring_cap == 0) return 0;

        uint32_t space = g_ring_cap - g_ring_used;
        if (bytes > space) {
            /* Keep partial writes aligned to whole PCM frames so an overrun
             * never desynchronizes channel / sample byte boundaries. */
            uint32_t keep        = (space / fb) * fb;
            g_pcm_bytes_dropped += (bytes - keep);
            bytes                = keep;
        }
        if (bytes > 0) {
            uint32_t first = std::min(g_ring_cap - g_ring_head, bytes);
            memcpy(g_ring + g_ring_head, data, first);
            if (bytes > first) {
                memcpy(g_ring, static_cast<const uint8_t*>(data) + first, bytes - first);
            }
            g_ring_head      = (g_ring_head + bytes) % g_ring_cap;
            g_ring_used     += bytes;
            accepted         = bytes;
            g_pcm_bytes_out += accepted;
        }
    }

    if (g_sink && g_sink->push && !g_output_plugin_opened) {
        AudioDrainToSink();
    }
    return accepted;
}

void AudioDrainToSink()
{
    if (g_output_plugin_opened || !g_sink || !g_sink->push) return;
    LockGuard lk(g_ring_lock);
    while (g_ring && g_ring_used > 0) {
        uint32_t chunk = std::min(g_ring_cap - g_ring_tail, g_ring_used);
        uint32_t taken = g_sink->push(g_sink->user, g_ring + g_ring_tail, chunk);
        if (taken == 0) break;
        taken        = std::min(taken, chunk);
        g_ring_tail  = (g_ring_tail + taken) % g_ring_cap;
        g_ring_used -= taken;
    }
}

uint64_t AudioPcmBytesOut()
{
    LockGuard lk(g_ring_lock);
    return g_pcm_bytes_out;
}

uint64_t AudioPcmBytesDropped()
{
    LockGuard lk(g_ring_lock);
    return g_pcm_bytes_dropped;
}

uint64_t AudioMixedFrames()
{
    LockGuard lk(g_ring_lock);
    return g_mixed_frames;
}

/* ------------------------------------------------------------------ */
/* Host output plugin API                                             */
/* ------------------------------------------------------------------ */

FMOD_RESULT RegisterHostOutput(const FMOD_OUTPUT_DESCRIPTION* desc, unsigned int* handle)
{
    if (!desc || !handle) return FMOD_ERR_INVALID_PARAM;
#if FMOD_VERSION >= 0x00020000
    if (desc->method != FMOD_OUTPUT_METHOD_MIX_DIRECT || desc->mixer) {
        Log(kLogError, "RegisterOutput: plugin '%s' is not callback MIX_DIRECT",
            desc->name ? desc->name : "?");
        return FMOD_ERR_UNSUPPORTED;
    }
#else
    if (desc->polling != 0 || desc->mixer) {
        Log(kLogError, "RegisterOutput: plugin '%s' is not callback MIX_DIRECT",
            desc->name ? desc->name : "?");
        return FMOD_ERR_UNSUPPORTED;
    }
#endif
    if (g_output_plugin_count >= kMaxOutputPlugins) return FMOD_ERR_MEMORY;
    int idx               = g_output_plugin_count++;
    g_output_plugins[idx] = *desc;
    unsigned int h        = static_cast<unsigned int>(idx + 1);
    *handle               = h;
    Log(kLogInfo, "registered host output plugin '%s' (version %u, handle %u)",
        desc->name ? desc->name : "?", desc->version, h);
    return FMOD_OK;
}

FMOD_RESULT SetHostOutputByPlugin(unsigned int handle)
{
    if (handle < 1 || handle > static_cast<unsigned int>(g_output_plugin_count))
        return FMOD_ERR_PLUGIN_MISSING;
    g_active_output_plugin = handle;
    Log(kLogInfo, "selected host output plugin '%s' (handle %u)",
        g_output_plugins[handle - 1].name ? g_output_plugins[handle - 1].name : "?",
        handle);
    return FMOD_OK;
}

FMOD_RESULT GetHostOutputByPlugin(unsigned int* handle)
{
    if (!handle) return FMOD_ERR_INVALID_PARAM;
    if (g_active_output_plugin == 0) return FMOD_ERR_PLUGIN_MISSING;
    *handle = g_active_output_plugin;
    return FMOD_OK;
}

bool HasHostOutputPlugin() { return g_active_output_plugin != 0; }

FMOD_RESULT HostOutputGetHandle(void** handle)
{
    if (!handle) return FMOD_ERR_INVALID_PARAM;
    *handle = nullptr;
    if (!g_output_plugin_opened || !g_active_output_plugin) return FMOD_OK;
    FMOD_OUTPUT_DESCRIPTION* desc = &g_output_plugins[g_active_output_plugin - 1];
    return desc->gethandle ? desc->gethandle(&g_output_state, handle) : FMOD_OK;
}

FMOD_RESULT HostOutputGetNumDrivers(int* numdrivers)
{
    if (!numdrivers) return FMOD_ERR_INVALID_PARAM;
    if (!g_active_output_plugin) return FMOD_ERR_PLUGIN_MISSING;
    FMOD_OUTPUT_DESCRIPTION* desc = &g_output_plugins[g_active_output_plugin - 1];
    if (!desc->getnumdrivers) {
        *numdrivers = 1;
        return FMOD_OK;
    }
    InitOutputStateCallbacks();
    return desc->getnumdrivers(&g_output_state, numdrivers);
}

FMOD_RESULT HostOutputGetDriverInfo(
    int id, char* name, int namelen, FMOD_GUID* guid, int* systemrate,
    FMOD_SPEAKERMODE* speakermode, int* speakermodechannels
)
{
    if (!g_active_output_plugin) return FMOD_ERR_PLUGIN_MISSING;
    FMOD_OUTPUT_DESCRIPTION* desc = &g_output_plugins[g_active_output_plugin - 1];
    if (!desc->getdriverinfo) return FMOD_ERR_UNSUPPORTED;
    if (id < 0) return FMOD_ERR_INVALID_PARAM;
    int numdrivers = 1;
    FMOD_RESULT r  = HostOutputGetNumDrivers(&numdrivers);
    if (r != FMOD_OK) return r;
    if (id >= numdrivers) return FMOD_ERR_INVALID_PARAM;
    int rate = 48000, ch = 2;
    FMOD_SPEAKERMODE mode = FMOD_SPEAKERMODE_STEREO;
    FMOD_GUID dummy_guid {};
    char dummy_name[64] {};
    InitOutputStateCallbacks();
    return desc->getdriverinfo(
        &g_output_state, id, name ? name : dummy_name,
        (name && namelen > 0) ? namelen : static_cast<int>(sizeof(dummy_name)),
        guid ? guid : &dummy_guid, systemrate ? systemrate : &rate,
        speakermode ? speakermode : &mode, speakermodechannels ? speakermodechannels : &ch
    );
}

FMOD_RESULT HostOutputSetDriver(int driver)
{
    g_selected_driver = driver;
    return FMOD_OK;
}

FMOD_RESULT HostOutputGetDriver(int* driver)
{
    if (!driver) return FMOD_ERR_INVALID_PARAM;
    *driver = g_selected_driver;
    return FMOD_OK;
}

#ifdef FAUXMOD_DIAG
AudioDiagStats GetAudioDiagStats()
{
    LockGuard lk(g_ring_lock);
    return {
        .pcm_bytes_out      = g_pcm_bytes_out,
        .pcm_bytes_dropped  = g_pcm_bytes_dropped,
        .pcm_underrun_bytes = g_pcm_underrun_bytes,
        .mixed_frames       = g_mixed_frames,
        .ring_used          = g_ring_used,
        .ring_cap           = g_ring_cap,
    };
}
#endif

} // namespace faux
