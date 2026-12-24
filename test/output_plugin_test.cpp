/* output_plugin_test.cpp - Host MIX_DIRECT output plugin and ring drop test.
 * SPDX-License-Identifier: MIT
 */
#include "../src/core/core_internal.hpp"
#include "fauxmod_api.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef F_CALLBACK
#define F_CALLBACK F_CALL
#endif

namespace {

int g_init_calls                 = 0;
int g_start_calls                = 0;
int g_stop_calls                 = 0;
int g_close_calls                = 0;
int g_native_sentinel            = 0x42;
FMOD_OUTPUT_STATE* g_saved_state = nullptr;

FMOD_RESULT F_CALLBACK MockGetNumDrivers(FMOD_OUTPUT_STATE*, int* numdrivers)
{
    *numdrivers = 2;
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK MockGetDriverInfo(
    FMOD_OUTPUT_STATE*, int id, char* name, int namelen, FMOD_GUID* guid, int* systemrate,
    FMOD_SPEAKERMODE* speakermode, int* speakermodechannels
)
{
    const char* label = (id == 0) ? "Mock Default" : "Mock Secondary";
    snprintf(name, static_cast<size_t>(namelen), "%s", label);
    memset(guid, 0, sizeof(*guid));
    *systemrate          = 48000;
    *speakermode         = FMOD_SPEAKERMODE_STEREO;
    *speakermodechannels = 2;
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK MockInit(
    FMOD_OUTPUT_STATE* state, int, FMOD_INITFLAGS, int* outputrate,
    FMOD_SPEAKERMODE* speakermode, int* speakermodechannels,
    FMOD_SOUND_FORMAT* outputformat, int,
#if FMOD_VERSION >= 0x00020203
    int*, int*,
#else
    int,
#endif
    void*
)
{
    g_init_calls++;
    g_saved_state        = state;
    *outputrate          = 48000;
    *speakermode         = FMOD_SPEAKERMODE_STEREO;
    *speakermodechannels = 2;
    *outputformat        = FMOD_SOUND_FORMAT_PCM16;
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK MockStart(FMOD_OUTPUT_STATE*)
{
    g_start_calls++;
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK MockStop(FMOD_OUTPUT_STATE*)
{
    g_stop_calls++;
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK MockClose(FMOD_OUTPUT_STATE*)
{
    g_close_calls++;
    g_saved_state = nullptr;
    return FMOD_OK;
}

FMOD_RESULT F_CALLBACK MockGetHandle(FMOD_OUTPUT_STATE*, void** handle)
{
    *handle = &g_native_sentinel;
    return FMOD_OK;
}

} // namespace

int main()
{
    using namespace faux;
    int failures = 0;
    auto check   = [&](bool ok, const char* what) {
        if (!ok) {
            fprintf(stderr, "FAIL: %s\n", what);
            failures++;
        }
    };

    FMOD_OUTPUT_DESCRIPTION desc {};
    desc.apiversion = FMOD_OUTPUT_PLUGIN_VERSION;
    desc.name       = "mock_direct";
    desc.version    = 1;
#if FMOD_VERSION >= 0x00020000
    desc.method = FMOD_OUTPUT_METHOD_MIX_DIRECT;
#else
    desc.polling = 0;
#endif
    desc.getnumdrivers = MockGetNumDrivers;
    desc.getdriverinfo = MockGetDriverInfo;
    desc.init          = MockInit;
    desc.start         = MockStart;
    desc.stop          = MockStop;
    desc.close         = MockClose;
    desc.gethandle     = MockGetHandle;

    AudioResetRing(64 * 1024, nullptr, 0);

    auto* sys = reinterpret_cast<FMOD_SYSTEM*>(static_cast<uintptr_t>(0x00100000u));
    unsigned int handle = 0;

    /* 1. Handle, parameter, and MIX_DIRECT method validation */
    check(
        FMOD_System_RegisterOutput(nullptr, &desc, &handle) == FMOD_ERR_INVALID_HANDLE,
        "RegisterOutput rejects null system"
    );
    check(
        FMOD_System_SetOutputByPlugin(nullptr, 1) == FMOD_ERR_INVALID_HANDLE,
        "SetOutputByPlugin rejects null system"
    );
    check(
        FMOD_System_GetOutputByPlugin(nullptr, &handle) == FMOD_ERR_INVALID_HANDLE,
        "GetOutputByPlugin rejects null system"
    );
    check(
        FMOD_System_RegisterOutput(sys, nullptr, &handle) == FMOD_ERR_INVALID_PARAM,
        "RegisterOutput rejects null description"
    );
    check(
        FMOD_System_RegisterOutput(sys, &desc, nullptr) == FMOD_ERR_INVALID_PARAM,
        "RegisterOutput rejects null handle out-param"
    );

    FMOD_OUTPUT_DESCRIPTION bad_desc = desc;
#if FMOD_VERSION >= 0x00020000
    bad_desc.method = FMOD_OUTPUT_METHOD_MIX_BUFFERED;
#else
    bad_desc.polling = 1;
#endif
    check(
        FMOD_System_RegisterOutput(sys, &bad_desc, &handle) == FMOD_ERR_UNSUPPORTED,
        "RegisterOutput rejects non-MIX_DIRECT plugin"
    );

    /* 2. Register and select callback MIX_DIRECT plugin on system */
    check(
        FMOD_System_RegisterOutput(sys, &desc, &handle) == FMOD_OK && handle == 1,
        "RegisterOutput returns handle 1"
    );
    check(FMOD_System_SetOutputByPlugin(sys, handle) == FMOD_OK, "select output plugin");
    FMOD_OUTPUTTYPE out_type = FMOD_OUTPUTTYPE_AUTODETECT;
    check(
        FMOD_System_GetOutput(sys, &out_type) == FMOD_OK &&
            out_type == FMOD_OUTPUTTYPE_UNKNOWN,
        "GetOutput reports UNKNOWN when plugin active"
    );

    /* 3. Driver enumeration, bounds checks, and driver selection */
    int ndrv = 0, drv = -1, drate = 0, dch = 0;
    char dname[128] {};
    FMOD_GUID guid {};
    FMOD_SPEAKERMODE mode = FMOD_SPEAKERMODE_DEFAULT;

    check(
        FMOD_System_GetNumDrivers(sys, &ndrv) == FMOD_OK && ndrv == 2, "numdrivers == 2"
    );
    check(
        FMOD_System_GetDriverInfo(
            sys, 0, dname, sizeof(dname), &guid, &drate, &mode, &dch
        ) == FMOD_OK &&
            strcmp(dname, "Mock Default") == 0 && drate == 48000 && dch == 2,
        "driver 0 is Mock Default (48000 Hz, 2 ch)"
    );
    check(
        FMOD_System_GetDriverInfo(
            sys, -1, dname, sizeof(dname), &guid, &drate, &mode, &dch
        ) == FMOD_ERR_INVALID_PARAM,
        "driver -1 rejected"
    );
    check(
        FMOD_System_GetDriverInfo(
            sys, ndrv + 5, dname, sizeof(dname), &guid, &drate, &mode, &dch
        ) == FMOD_ERR_INVALID_PARAM,
        "out-of-range driver rejected"
    );
    check(
        FMOD_System_SetDriver(sys, 1) == FMOD_OK &&
            FMOD_System_GetDriver(sys, &drv) == FMOD_OK && drv == 1,
        "set/get driver round-trip"
    );
    check(FMOD_System_SetDriver(sys, 0) == FMOD_OK, "reset driver to 0");

    /* 4. Open sink, inspect output handle, push/pull PCM, verify underrun silence */
    int rate = 48000, ch = 2, fmt = FAUX_WIRE_PCM16;
    check(AudioOpenSink(&rate, &ch, &fmt, 256, 4) == 0, "AudioOpenSink succeeds");
    check(
        g_init_calls == 1 && g_start_calls == 1 && g_saved_state &&
            g_saved_state->readfrommixer,
        "plugin init/start called with readfrommixer"
    );
    void* native_h = nullptr;
    check(
        FMOD_System_GetOutputHandle(sys, &native_h) == FMOD_OK &&
            native_h == &g_native_sentinel,
        "GetOutputHandle forwards to plugin gethandle"
    );

    uint8_t in_pcm[256 * 4];
    uint8_t out_pcm[256 * 4];
    for (size_t i = 0; i < sizeof(in_pcm); ++i) {
        in_pcm[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xffu);
    }
    memset(out_pcm, 0xaa, sizeof(out_pcm));

    check(
        AudioPushPcm(in_pcm, sizeof(in_pcm)) == sizeof(in_pcm), "push 256 PCM16 frames"
    );
    if (g_saved_state && g_saved_state->readfrommixer) {
        check(
            g_saved_state->readfrommixer(g_saved_state, out_pcm, 256) == FMOD_OK &&
                memcmp(in_pcm, out_pcm, sizeof(in_pcm)) == 0,
            "readfrommixer returns exact pushed PCM"
        );
        uint8_t pad[64 * 4];
        memset(pad, 0x55, sizeof(pad));
        bool all_zero = true;
        check(
            g_saved_state->readfrommixer(g_saved_state, pad, 64) == FMOD_OK,
            "readfrommixer on empty ring returns FMOD_OK"
        );
        for (uint8_t b : pad) {
            if (b != 0) all_zero = false;
        }
        check(all_zero, "readfrommixer zero-fills on underrun");
    }

    /* 5. Close keeps registered plugins (System::close); SetOutput deselects;
     *    ClearOutputPlugins drops registry (System::release). */
    AudioCloseSink();
    check(g_stop_calls == 1 && g_close_calls == 1, "AudioCloseSink calls stop and close");
    handle = 0;
    check(
        FMOD_System_GetOutputByPlugin(sys, &handle) == FMOD_OK && handle == 1,
        "registered plugin survives AudioCloseSink"
    );
    check(
        FMOD_System_SetOutput(sys, FMOD_OUTPUTTYPE_NOSOUND) == FMOD_OK,
        "SetOutput switches away from plugin"
    );
    check(
        FMOD_System_GetOutputByPlugin(sys, &handle) == FMOD_ERR_PLUGIN_MISSING,
        "SetOutput clears active plugin handle"
    );
    check(
        FMOD_System_SetOutputByPlugin(sys, 1) == FMOD_OK,
        "previously registered plugin can be re-selected before release"
    );

    AudioClearOutputPlugins();
    check(!HasHostOutputPlugin(), "AudioClearOutputPlugins clears active plugin");
    check(
        FMOD_System_SetOutputByPlugin(sys, 1) == FMOD_ERR_PLUGIN_MISSING,
        "released system clears registered plugins"
    );

    /* 6. Whole-frame drop alignment (24-bit stereo = 6 B/frame, 20 B ring -> 18/6) */
    fauxmod_sink hold {};
    hold.name = "hold";
    hold.open = [](void*, int*, int*, int*, int, int) { return 0; };
    AudioResetRing(20, &hold, 0);
    int r24 = 48000, ch2 = 2, fmt24 = FAUX_WIRE_PCM24;
    if (AudioOpenSink(&r24, &ch2, &fmt24, 64, 4) == 0) {
        uint8_t pcm[24] {};
        check(
            AudioPushPcm(pcm, sizeof(pcm)) == 18 && AudioPcmBytesDropped() == 6,
            "frame-aligned drop 18/6"
        );
        AudioCloseSink();
    } else {
        check(false, "AudioOpenSink(PCM24)");
    }

    printf(
        "Host output plugin test: drivers=%d default='%s' (%d Hz, %d ch); %d failures\n",
        ndrv, dname, drate, dch, failures
    );
    return failures ? 1 : 0;
}
