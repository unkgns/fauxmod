/* fauxmod_api.h - public header exposing the FMOD C API alongside fauxmod.h.
 *
 * Includes vendor <fmod.h>, <fmod_output.h>, and <fmod_studio.h> extracted from
 * FAUXMOD_FMOD_SDK at configure time, plus FMOD_SDL_Register and Bus userdata
 * entry points.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FAUXMOD_API_H
#define FAUXMOD_API_H

#include <stdbool.h>

#include "fauxmod.h"
#include <fmod.h>
#include <fmod_output.h>
#include <fmod_studio.h>

#define FAUXMOD_VERSION_1_10 0x00011020u
#define FAUXMOD_VERSION_2_02 0x00020235u
#define FAUXMOD_VERSION_2_03 0x00020315u
#define FAUXMOD_VERSION_2_04 0x00020400u

#ifdef __cplusplus
extern "C" {
#endif

void FMOD_SDL_Register(FMOD_SYSTEM* system);

/* Bus userdata entry points for FMOD 1.10 managed bindings */
FMOD_RESULT FMOD_Studio_Bus_GetUserData(FMOD_STUDIO_BUS* bus, void** userdata);
FMOD_RESULT FMOD_Studio_Bus_SetUserData(FMOD_STUDIO_BUS* bus, void* userdata);

#ifdef __cplusplus
}
#endif

#endif /* FAUXMOD_API_H */
