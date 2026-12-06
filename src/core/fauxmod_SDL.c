/* SDL Audio Output Plugin
 *
 * FMOD_SDL adapted for fauxmod.
 *
 * Copyright (c) 2018-2026 Ethan Lee
 * Copyright (c) 2026-2026 gns
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * In no event will the authors be held liable for any damages arising from
 * the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 * claim that you wrote the original software. If you use this software in a
 * product, an acknowledgment in the product documentation would be
 * appreciated but is not required.
 *
 * 2. Altered source versions must be plainly marked as such, and must not be
 * misrepresented as being the original software.
 *
 * 3. This notice may not be removed or altered from any source distribution.
 *
 * Ethan "flibitijibibo" Lee <flibitijibibo@flibitijibibo.com>
 * gns <gns@nullptr.world>
 */

#include <fmod.h>
#include <fmod_output.h>

#if defined(__GNUC__) || defined(__clang__)
#define FAUX_SDL_EXPORT __attribute__((visibility("default")))
#else
#define FAUX_SDL_EXPORT F_EXPORT
#endif

#ifndef F_CALLBACK
#define F_CALLBACK F_CALL
#endif

#ifndef UNUSED
#define UNUSED(x) ((void)(x))
#endif

#ifdef FAUXMOD_HAVE_SDL3
#include <SDL3/SDL.h>

#define FMOD_SDL_VERSION 260626

typedef struct FMOD_SDL_Device
{
	SDL_AudioStream *device;
	void *stagingBuffer;
	size_t stagingLen;
	Uint8 frameSize;
} FMOD_SDL_Device;

static void FMOD_SDL_MixCallback(
	void *userdata,
	SDL_AudioStream *stream,
	int additional_amount,
	int total_amount
) {
	FMOD_OUTPUT_STATE *output_state = (FMOD_OUTPUT_STATE*) userdata;
	FMOD_SDL_Device *dev = (FMOD_SDL_Device*) output_state->plugindata;
	UNUSED(total_amount);
	while (additional_amount > 0)
	{
		if (output_state->readfrommixer(
			output_state,
			dev->stagingBuffer,
			(unsigned int)(dev->stagingLen / dev->frameSize)
		) == FMOD_OK) {
			SDL_PutAudioStreamData(
				stream,
				dev->stagingBuffer,
				(int)dev->stagingLen
			);
		}
		else
		{
			SDL_Log("readfrommixer failed early");
		}
		additional_amount -= (int)dev->stagingLen;
	}
}

static FMOD_RESULT F_CALLBACK FMOD_SDL_GetNumDrivers(
	FMOD_OUTPUT_STATE *output_state,
	int *numdrivers
) {
	UNUSED(output_state);
	SDL_free(SDL_GetAudioPlaybackDevices(numdrivers));
	if (*numdrivers > 0)
	{
		*numdrivers += 1;
	}
	return FMOD_OK;
}

static FMOD_RESULT F_CALLBACK FMOD_SDL_GetDriverInfo(
	FMOD_OUTPUT_STATE *output_state,
	int id,
	char *name,
	int namelen,
	FMOD_GUID *guid,
	int *systemrate,
	FMOD_SPEAKERMODE *speakermode,
	int *speakermodechannels
) {
	const char *envvar;
	SDL_AudioSpec spec;
	int devcount;
	SDL_AudioDeviceID *devs;
	UNUSED(output_state);

	devs = SDL_GetAudioPlaybackDevices(&devcount);

	SDL_strlcpy(
		name,
		(id == 0) ? "SDL Default" : SDL_GetAudioDeviceName(devs[id - 1]),
		(size_t)namelen
	);

	SDL_memset(guid, '\0', sizeof(FMOD_GUID));

	envvar = SDL_getenv("SDL_AUDIO_FREQUENCY");
	*systemrate = (envvar != NULL) ? SDL_atoi(envvar) : 0;

	envvar = SDL_getenv("SDL_AUDIO_CHANNELS");
	*speakermodechannels = (envvar != NULL) ? SDL_atoi(envvar) : 0;

	SDL_zero(spec);
	if (id == 0)
	{
		if (!SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL))
		{
			SDL_zero(spec);
		}
	}
	else if (devs != NULL && (id - 1) < devcount)
	{
		SDL_GetAudioDeviceFormat(devs[id - 1], &spec, NULL);
	}
	SDL_free(devs);

	if ((spec.freq > 0) && (*systemrate <= 0))
	{
		*systemrate = spec.freq;
	}
	if ((spec.channels > 0) && (*speakermodechannels <= 0))
	{
		*speakermodechannels = spec.channels;
	}

	if (*systemrate <= 0)
	{
		*systemrate = 48000;
	}
	if (*speakermodechannels <= 0)
	{
		*speakermodechannels = 2;
	}

	switch (*speakermodechannels)
	{
	#define SPEAKERS(count, type) \
		case count: *speakermode = FMOD_SPEAKERMODE_##type; break;
	SPEAKERS(1, MONO)
	SPEAKERS(2, STEREO)
	SPEAKERS(4, QUAD)
	SPEAKERS(5, SURROUND)
	SPEAKERS(6, 5POINT1)
	SPEAKERS(8, 7POINT1)
	SPEAKERS(12, 7POINT1POINT4)
	#undef SPEAKERS
	default:
		SDL_Log("Unrecognized speaker layout!");
		return FMOD_ERR_OUTPUT_FORMAT;
	}

	return FMOD_OK;
}

static FMOD_RESULT F_CALLBACK FMOD_SDL_Init(
	FMOD_OUTPUT_STATE *output_state,
	int selecteddriver,
	FMOD_INITFLAGS flags,
	int *outputrate,
	FMOD_SPEAKERMODE *speakermode,
	int *speakermodechannels,
	FMOD_SOUND_FORMAT *outputformat,
	int dspbufferlength,
#if FMOD_VERSION >= 0x00020203
	int *dspnumbuffers,
	int *dspnumadditionalbuffers,
#else
	int dspnumbuffers,
#endif
	void *extradriverdata
) {
	FMOD_SDL_Device *device;
	SDL_AudioDeviceID devID;
	SDL_AudioSpec spec;
	const char *envvar;
	UNUSED(flags);
	UNUSED(dspnumbuffers);
#if FMOD_VERSION >= 0x00020203
	UNUSED(dspnumadditionalbuffers);
#endif

	if (extradriverdata != NULL)
	{
		const char *streamname = (const char*) extradriverdata;
		SDL_SetHint(SDL_HINT_AUDIO_DEVICE_APP_ICON_NAME, streamname);
	}

	if (selecteddriver == 0)
	{
		devID = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
	}
	else
	{
		int devcount = 0;
		SDL_AudioDeviceID *devs = SDL_GetAudioPlaybackDevices(&devcount);
		devID = (devs != NULL && (selecteddriver - 1) < devcount)
			? devs[selecteddriver - 1]
			: SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
		SDL_free(devs);
	}
	if (!SDL_GetAudioDeviceFormat(devID, &spec, NULL))
	{
		SDL_zero(spec);

		envvar = SDL_getenv("SDL_AUDIO_FREQUENCY");
		if (envvar != NULL)
		{
			spec.freq = SDL_atoi(envvar);
		}
		envvar = SDL_getenv("SDL_AUDIO_CHANNELS");
		if (envvar != NULL)
		{
			spec.channels = SDL_atoi(envvar);
		}
	}

	if (*outputrate > 0)
	{
		spec.freq = *outputrate;
	}
	if (*speakermodechannels > 0)
	{
		spec.channels = *speakermodechannels;
	}
	switch (*outputformat)
	{
	#define FORMAT(fmod, sdl) \
		case FMOD_SOUND_FORMAT_##fmod: spec.format = SDL_AUDIO_##sdl; break;
	FORMAT(PCM8, S8)
	FORMAT(PCM16, S16)
	FORMAT(PCM32, S32)
	FORMAT(PCMFLOAT, F32)
	#undef FORMAT
	default:
		SDL_Log("Unsupported FMOD PCM format!");
		return FMOD_ERR_OUTPUT_FORMAT;
	}

	device = (FMOD_SDL_Device*) SDL_malloc(sizeof(FMOD_SDL_Device));
	if (device == NULL)
	{
		return FMOD_ERR_MEMORY;
	}
	device->device = SDL_OpenAudioDeviceStream(
		devID,
		&spec,
		FMOD_SDL_MixCallback,
		output_state
	);
	if (device->device == NULL)
	{
		SDL_free(device);
		SDL_Log("SDL_OpenAudioDeviceStream failed: %s", SDL_GetError());
		return FMOD_ERR_OUTPUT_INIT;
	}

	*outputrate = spec.freq;
	*speakermodechannels = spec.channels;
	switch (spec.channels)
	{
	#define SPEAKERS(count, type) \
		case count: *speakermode = FMOD_SPEAKERMODE_##type; break;
	SPEAKERS(1, MONO)
	SPEAKERS(2, STEREO)
	SPEAKERS(4, QUAD)
	SPEAKERS(5, SURROUND)
	SPEAKERS(6, 5POINT1)
	SPEAKERS(8, 7POINT1)
	SPEAKERS(12, 7POINT1POINT4)
	#undef SPEAKERS
	default:
		SDL_DestroyAudioStream(device->device);
		SDL_free(device);
		SDL_Log("Unrecognized speaker layout!");
		return FMOD_ERR_OUTPUT_INIT;
	}
	switch (spec.format)
	{
	#define FORMAT(sdl, fmod, size) \
		case SDL_AUDIO_##sdl: \
			*outputformat = FMOD_SOUND_FORMAT_##fmod; \
			device->frameSize = size; \
			break;
	FORMAT(S8, PCM8, 1)
	FORMAT(S16, PCM16, 2)
	FORMAT(S32, PCM32, 4)
	FORMAT(F32, PCMFLOAT, 4)
	#undef FORMAT
	default:
		SDL_DestroyAudioStream(device->device);
		SDL_free(device);
		SDL_Log("Unexpected SDL audio format!");
		return FMOD_ERR_OUTPUT_INIT;
	}
	device->frameSize = (Uint8)(device->frameSize * (Uint8)spec.channels);

	device->stagingLen = (size_t)dspbufferlength * (size_t)device->frameSize;
	device->stagingBuffer = SDL_malloc(device->stagingLen);
	if (device->stagingBuffer == NULL)
	{
		SDL_DestroyAudioStream(device->device);
		SDL_free(device);
		return FMOD_ERR_OUTPUT_INIT;
	}

	output_state->plugindata = device;
	return FMOD_OK;
}

static FMOD_RESULT F_CALLBACK FMOD_SDL_Start(FMOD_OUTPUT_STATE *output_state)
{
	FMOD_SDL_Device *dev = (FMOD_SDL_Device*) output_state->plugindata;
	SDL_ResumeAudioStreamDevice(dev->device);
	return FMOD_OK;
}

static FMOD_RESULT F_CALLBACK FMOD_SDL_Stop(FMOD_OUTPUT_STATE *output_state)
{
	FMOD_SDL_Device *dev = (FMOD_SDL_Device*) output_state->plugindata;
	SDL_PauseAudioStreamDevice(dev->device);
	return FMOD_OK;
}

static FMOD_RESULT F_CALLBACK FMOD_SDL_Close(FMOD_OUTPUT_STATE *output_state)
{
	FMOD_SDL_Device *dev = (FMOD_SDL_Device*) output_state->plugindata;
	SDL_DestroyAudioStream(dev->device);
	SDL_free(dev->stagingBuffer);
	SDL_free(dev);
	return FMOD_OK;
}

static FMOD_OUTPUT_DESCRIPTION FMOD_SDL_Driver =
{
	.apiversion    = FMOD_OUTPUT_PLUGIN_VERSION,
	.name          = "FMOD_SDL",
	.version       = FMOD_SDL_VERSION,
#if FMOD_VERSION >= 0x00020000
	.method        = FMOD_OUTPUT_METHOD_MIX_DIRECT,
#else
	.polling       = 0,
#endif
	.getnumdrivers = FMOD_SDL_GetNumDrivers,
	.getdriverinfo = FMOD_SDL_GetDriverInfo,
	.init          = FMOD_SDL_Init,
	.start         = FMOD_SDL_Start,
	.stop          = FMOD_SDL_Stop,
	.close         = FMOD_SDL_Close
};

FAUX_SDL_EXPORT void FMOD_SDL_Register(FMOD_SYSTEM *system)
{
	unsigned int handle = 0;
	const char *no_sdl = SDL_getenv("FAUXMOD_NO_SDL");
	if (no_sdl != NULL && no_sdl[0] == '1')
	{
		return;
	}
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
	{
		SDL_Log("SDL_INIT_AUDIO failed: %s", SDL_GetError());
		return;
	}
	FMOD_System_RegisterOutput(system, &FMOD_SDL_Driver, &handle);
	FMOD_System_SetOutputByPlugin(system, handle);
}

#else /* !FAUXMOD_HAVE_SDL3 */

FAUX_SDL_EXPORT void FMOD_SDL_Register(FMOD_SYSTEM *system)
{
	UNUSED(system);
}

#endif /* FAUXMOD_HAVE_SDL3 */
