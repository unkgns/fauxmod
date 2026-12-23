/* sdl_queue_test.cpp - Host output plugin and FMOD_SDL (SDL3) registration test.
 * SPDX-License-Identifier: MIT
 */
#include "../src/core/core_internal.hpp"
#include "fauxmod_api.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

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

    SDL_setenv_unsafe("SDL_AUDIODRIVER", "dummy", 1);
    SDL_unsetenv_unsafe("FAUXMOD_NO_SDL");

    AudioResetRing(64 * 1024, nullptr, 0);
    FMOD_SDL_Register(nullptr);
    if (!HasHostOutputPlugin()) {
        fprintf(stderr, "FAIL: FMOD_SDL_Register inactive\n");
        return 1;
    }

    unsigned int handle = 0;
    int ndrv = 0, rate = 48000, ch = 2, fmt = FAUX_WIRE_PCM16, drate = 0, dch = 0;
    char dname[128] {};
    FMOD_GUID guid {};
    FMOD_SPEAKERMODE mode = FMOD_SPEAKERMODE_DEFAULT;

    check(GetHostOutputByPlugin(&handle) == FMOD_OK && handle == 1, "plugin handle == 1");
    check(HostOutputGetNumDrivers(&ndrv) == FMOD_OK && ndrv >= 1, "numdrivers >= 1");
    check(
        HostOutputGetDriverInfo(0, dname, sizeof(dname), &guid, &drate, &mode, &dch) ==
                FMOD_OK &&
            strcmp(dname, "SDL Default") == 0,
        "driver 0 is SDL Default"
    );
    check(
        HostOutputGetDriverInfo(-1, dname, sizeof(dname), &guid, &drate, &mode, &dch) ==
            FMOD_ERR_INVALID_PARAM,
        "driver -1 rejected"
    );
    check(
        HostOutputGetDriverInfo(
            ndrv + 5, dname, sizeof(dname), &guid, &drate, &mode, &dch
        ) == FMOD_ERR_INVALID_PARAM,
        "out-of-range driver rejected"
    );
    if (AudioOpenSink(&rate, &ch, &fmt, 1024, 4) != 0) {
        fprintf(stderr, "FAIL: AudioOpenSink\n");
        return 1;
    }
    AudioCloseSink();

    /* Whole-frame drop alignment (24-bit stereo = 6 B/frame, 20 B ring -> 18 accepted, 6 dropped). */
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
        "FMOD_SDL (SDL3) host output plugin test: drivers=%d default='%s' (%d Hz, %d "
        "ch); %d failures\n",
        ndrv, dname, drate, dch, failures
    );
    return failures ? 1 : 0;
}
