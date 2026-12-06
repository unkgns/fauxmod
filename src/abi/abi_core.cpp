/* abi_core.cpp - Compile-time FMOD Core C, FMOD5_*, and C++ FMOD::* frontend.
 *
 * Compiled directly against the official vendor <fmod.h>, <fmod_output.h>, and
 * <fmod.hpp> headers extracted from FAUXMOD_FMOD_SDK (1.10 or 2.x).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DLL_EXPORTS
#define DLL_EXPORTS 1
#endif
#ifndef F_USE_ATTRIBUTE
#define F_USE_ATTRIBUTE 1
#endif

#include <stdbool.h>
#include <fmod.h>
#include <fmod_output.h>
#include <fmod.hpp>

#include "../core/core_internal.hpp"
#include "cpp_forward.hpp"

#include <string.h>

using namespace faux;

static_assert(sizeof(FMOD_GUID) == sizeof(faux_wire_guid), "FMOD_GUID size");
static_assert(sizeof(FMOD_VECTOR) == sizeof(faux_wire_vec3), "FMOD_VECTOR size");
static_assert(sizeof(FMOD_3D_ATTRIBUTES) == sizeof(faux_wire_3d_attributes),
              "FMOD_3D_ATTRIBUTES size");

/* ------------------------------------------------------------------ */
/* Core Global Functions                                              */
/* ------------------------------------------------------------------ */

extern "C" {

FMOD_RESULT F_API FMOD_Memory_Initialize(void *poolmem, int poollen,
                                         FMOD_MEMORY_ALLOC_CALLBACK useralloc,
                                         FMOD_MEMORY_REALLOC_CALLBACK userrealloc,
                                         FMOD_MEMORY_FREE_CALLBACK userfree,
                                         FMOD_MEMORY_TYPE memtypeflags) {
    Log(kLogWarn,
        "Memory_Initialize: native allocator callbacks not forwarded "
        "(pool=%p len=%d alloc=%p realloc=%p free=%p memtype=0x%x)",
        poolmem, poollen, reinterpret_cast<void *>(useralloc),
        reinterpret_cast<void *>(userrealloc),
        reinterpret_cast<void *>(userfree),
        static_cast<unsigned>(memtypeflags));
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Memory_GetStats(int *currentalloced, int *maxalloced,
                                       FMOD_BOOL blocking) {
    ApiScope scope;
    auto p_cur = scope.alloc<int32_t>();
    auto p_max = scope.alloc<int32_t>();
    if (!p_cur || !p_max) return FMOD_ERR_MEMORY;

    int32_t r = wire::Memory_GetStats(p_cur, p_max, static_cast<int32_t>(blocking));
    if (r == FMOD_OK) {
        if (currentalloced) *currentalloced = ReadVal(p_cur);
        if (maxalloced) *maxalloced = ReadVal(p_max);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Debug_Initialize(FMOD_DEBUG_FLAGS flags,
                                        FMOD_DEBUG_MODE mode,
                                        FMOD_DEBUG_CALLBACK callback,
                                        const char *filename) {
    SetDebugCallback(reinterpret_cast<void *>(callback), flags,
                     static_cast<int>(mode));
    int32_t wire_mode = (mode == FMOD_DEBUG_MODE_CALLBACK)
                            ? static_cast<int32_t>(FMOD_DEBUG_MODE_TTY)
                            : static_cast<int32_t>(mode);
    if (!fauxmod_is_started()) return FMOD_OK;

    ApiScope scope;
    auto g_fn = scope.dup_str(filename);
    int32_t r = wire::Debug_Initialize(static_cast<uint32_t>(flags), wire_mode, g_fn);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_File_SetDiskBusy(int busy) {
    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::File_SetDiskBusy(static_cast<int32_t>(busy)));
}

FMOD_RESULT F_API FMOD_File_GetDiskBusy(int *busy) {
    ApiScope scope;
    auto p_busy = scope.alloc<int32_t>();
    if (!p_busy) return FMOD_ERR_MEMORY;

    int32_t r = wire::File_GetDiskBusy(p_busy);
    if (r == FMOD_OK && busy) *busy = ReadVal(p_busy);
    return static_cast<FMOD_RESULT>(r);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Thread_SetAttributes(FMOD_THREAD_TYPE type,
                                            FMOD_THREAD_AFFINITY affinity,
                                            FMOD_THREAD_PRIORITY priority,
                                            FMOD_THREAD_STACK_SIZE stacksize) {
    UNUSED(type, affinity, priority, stacksize);
    return FMOD_OK;
}
#endif

/* ------------------------------------------------------------------ */
/* Core System                                                        */
/* ------------------------------------------------------------------ */

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_System_Create(FMOD_SYSTEM **system,
                                     unsigned int headerversion)
#else
FMOD_RESULT F_API FMOD_System_Create(FMOD_SYSTEM **system)
#endif
{
#if FMOD_VERSION >= 0x00020000
    UNUSED(headerversion);
#endif
    if (!system) return FMOD_ERR_INVALID_PARAM;
    *system = nullptr;
    if (EnsureAutoStarted() != 0) return FMOD_ERR_INITIALIZATION;

    ApiScope scope;
    auto p_out = scope.alloc<GuestHandle<FMOD_SYSTEM>>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_Create(p_out);
    if (r == FMOD_OK) {
        GuestHandle<FMOD_SYSTEM> out_h = ReadVal(p_out);
        RecordCoreSystem(out_h);
        *system = out_h.to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_Release(FMOD_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    DeactivateSystemAudio();
    ReclaimObjectUserData(h);

    int32_t r;
    {
        ApiScope scope;
        r = wire::System_Release(h);
        if (CurrentCoreSystem() == h) RecordCoreSystem(GuestHandle<FMOD_SYSTEM>{});
        ReleaseDspLockHold();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_Init(FMOD_SYSTEM *system, int maxchannels,
                                   FMOD_INITFLAGS flags,
                                   void *extradriverdata) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (extradriverdata) {
        Log(kLogInfo, "System_Init: native extradriverdata %p is not forwarded",
            extradriverdata);
    }
    RecordCoreSystem(h);

    FMOD_RESULT pr = PrepareGuestDriver(h);
    if (pr != FMOD_OK) return pr;

    int32_t r;
    {
        ApiScope scope;
        r = wire::System_Init(h, static_cast<int32_t>(maxchannels),
                            static_cast<uint32_t>(flags));
    }
    if (r == FMOD_OK) {
        ActivateSystemAudio(h);
    } else {
        AudioCloseSink();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_Close(FMOD_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    DeactivateSystemAudio();

    int32_t r;
    {
        ApiScope scope;
        r = wire::System_Close(h);
        if (r == FMOD_OK) ReleaseDspLockHold();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_Update(FMOD_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    /* Defer frame update rather than stalling renderer during background bank load */
    if (!TryAcquireApiLock()) return FMOD_OK;
    uint32_t saved = ScratchGetCursor();
    int32_t r = wire::System_Update(h);
    ScratchSetCursor(saved);
    ReleaseApiLock();
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_SetOutput(FMOD_SYSTEM *system,
                                        FMOD_OUTPUTTYPE output) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    switch (output) {
    case FMOD_OUTPUTTYPE_AUTODETECT:
    case FMOD_OUTPUTTYPE_NOSOUND:
    case FMOD_OUTPUTTYPE_NOSOUND_NRT:
    case FMOD_OUTPUTTYPE_WEBAUDIO:
    case FMOD_OUTPUTTYPE_WAVWRITER:
    case FMOD_OUTPUTTYPE_WAVWRITER_NRT:
        return FMOD_OK;
    default:
        return FMOD_ERR_UNSUPPORTED;
    }
}

FMOD_RESULT F_API FMOD_System_GetOutput(FMOD_SYSTEM *system,
                                        FMOD_OUTPUTTYPE *output) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (output) *output = FMOD_OUTPUTTYPE_WEBAUDIO;
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_System_GetNumDrivers(FMOD_SYSTEM *system,
                                            int *numdrivers) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (HasHostOutputPlugin()) return HostOutputGetNumDrivers(numdrivers);

    ApiScope scope;
    auto p_num = scope.alloc<int32_t>();
    if (!p_num) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetNumDrivers(h, p_num);
    if (r == FMOD_OK && numdrivers) *numdrivers = ReadVal(p_num);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_GetDriverInfo(FMOD_SYSTEM *system, int id,
                                            char *name, int namelen,
                                            FMOD_GUID *guid, int *systemrate,
                                            FMOD_SPEAKERMODE *speakermode,
                                            int *speakermodechannels) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (HasHostOutputPlugin()) {
        return HostOutputGetDriverInfo(id, name, namelen, guid, systemrate,
                                       speakermode, speakermodechannels);
    }

    ApiScope scope;
    int cap = namelen > 0 ? namelen : 256;
    auto g_name = scope.alloc<char>(static_cast<size_t>(cap));
    auto p_info = scope.alloc<faux_wire_driver_info>();
    if (!g_name || !p_info) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetDriverInfo(h, static_cast<int32_t>(id), g_name,
                                           static_cast<int32_t>(cap), p_info);
    if (r == FMOD_OK) {
        if (name && namelen > 0) ReadCStr(g_name, name, static_cast<size_t>(namelen));
        faux_wire_driver_info info = ReadVal(p_info);
        if (guid) memcpy(guid, &info.guid, sizeof(*guid));
        if (systemrate) *systemrate = info.systemrate;
        if (speakermode) *speakermode = static_cast<FMOD_SPEAKERMODE>(info.speakermode);
        if (speakermodechannels) *speakermodechannels = info.speakermodechannels;
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_SetDriver(FMOD_SYSTEM *system, int driver) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (HasHostOutputPlugin()) return HostOutputSetDriver(driver);

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::System_SetDriver(h, static_cast<int32_t>(driver)));
}

FMOD_RESULT F_API FMOD_System_GetDriver(FMOD_SYSTEM *system, int *driver) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (HasHostOutputPlugin()) return HostOutputGetDriver(driver);

    ApiScope scope;
    auto p_drv = scope.alloc<int32_t>();
    if (!p_drv) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetDriver(h, p_drv);
    if (r == FMOD_OK && driver) *driver = ReadVal(p_drv);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_SetSoftwareChannels(FMOD_SYSTEM *system,
                                                  int numsoftwarechannels) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::System_SetSoftwareChannels(h, static_cast<int32_t>(numsoftwarechannels)));
}

FMOD_RESULT F_API FMOD_System_GetSoftwareChannels(FMOD_SYSTEM *system,
                                                  int *numsoftwarechannels) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_n = scope.alloc<int32_t>();
    if (!p_n) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetSoftwareChannels(h, p_n);
    if (r == FMOD_OK && numsoftwarechannels) *numsoftwarechannels = ReadVal(p_n);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_SetSoftwareFormat(FMOD_SYSTEM *system,
                                                int samplerate,
                                                FMOD_SPEAKERMODE speakermode,
                                                int numrawspeakers) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::System_SetSoftwareFormat(h, static_cast<int32_t>(samplerate),
                                       static_cast<int32_t>(speakermode),
                                       static_cast<int32_t>(numrawspeakers)));
}

FMOD_RESULT F_API FMOD_System_GetSoftwareFormat(FMOD_SYSTEM *system,
                                                int *samplerate,
                                                FMOD_SPEAKERMODE *speakermode,
                                                int *numrawspeakers) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_rate = scope.alloc<int32_t>();
    auto p_mode = scope.alloc<int32_t>();
    auto p_raw  = scope.alloc<int32_t>();
    if (!p_rate || !p_mode || !p_raw) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetSoftwareFormat(h, p_rate, p_mode, p_raw);
    if (r == FMOD_OK) {
        if (samplerate) *samplerate = ReadVal(p_rate);
        if (speakermode) *speakermode = static_cast<FMOD_SPEAKERMODE>(ReadVal(p_mode));
        if (numrawspeakers) *numrawspeakers = ReadVal(p_raw);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_SetDSPBufferSize(FMOD_SYSTEM *system,
                                               unsigned int bufferlength,
                                               int numbuffers) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::System_SetDSPBufferSize(h, static_cast<uint32_t>(bufferlength),
                                       static_cast<int32_t>(numbuffers)));
}

FMOD_RESULT F_API FMOD_System_GetDSPBufferSize(FMOD_SYSTEM *system,
                                               unsigned int *bufferlength,
                                               int *numbuffers) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_len = scope.alloc<uint32_t>();
    auto p_num = scope.alloc<int32_t>();
    if (!p_len || !p_num) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetDSPBufferSize(h, p_len, p_num);
    if (r == FMOD_OK) {
        if (bufferlength) *bufferlength = ReadVal(p_len);
        if (numbuffers) *numbuffers = ReadVal(p_num);
    }
    return static_cast<FMOD_RESULT>(r);
}

#if FMOD_VERSION >= 0x00020300
FMOD_RESULT F_API FMOD_System_GetVersion(FMOD_SYSTEM *system,
                                         unsigned int *version,
                                         unsigned int *buildnumber)
#else
FMOD_RESULT F_API FMOD_System_GetVersion(FMOD_SYSTEM *system,
                                         unsigned int *version)
#endif
{
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (version) *version = FMOD_VERSION;
#if FMOD_VERSION >= 0x00020300
    if (buildnumber) {
        ApiScope scope;
        auto p_v = scope.alloc<uint32_t>();
        auto p_b = scope.alloc<uint32_t>();
        if (p_v && p_b && wire::System_GetVersion(h, p_v, p_b) == FMOD_OK) {
            *buildnumber = ReadVal(p_b);
        } else {
            *buildnumber = 0;
        }
    }
#endif
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_System_Set3DSettings(FMOD_SYSTEM *system,
                                            float dopplerscale,
                                            float distancefactor,
                                            float rolloffscale) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::System_Set3DSettings(h, dopplerscale, distancefactor, rolloffscale));
}

FMOD_RESULT F_API FMOD_System_Get3DSettings(FMOD_SYSTEM *system,
                                            float *dopplerscale,
                                            float *distancefactor,
                                            float *rolloffscale) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_d = scope.alloc<float>();
    auto p_f = scope.alloc<float>();
    auto p_r = scope.alloc<float>();
    if (!p_d || !p_f || !p_r) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_Get3DSettings(h, p_d, p_f, p_r);
    if (r == FMOD_OK) {
        if (dopplerscale) *dopplerscale = ReadVal(p_d);
        if (distancefactor) *distancefactor = ReadVal(p_f);
        if (rolloffscale) *rolloffscale = ReadVal(p_r);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_MixerSuspend(FMOD_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::System_MixerSuspend(h));
}

FMOD_RESULT F_API FMOD_System_MixerResume(FMOD_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::System_MixerResume(h));
}

FMOD_RESULT F_API FMOD_System_GetChannelsPlaying(FMOD_SYSTEM *system,
                                                 int *channels,
                                                 int *realchannels) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_ch   = scope.alloc<int32_t>();
    auto p_real = scope.alloc<int32_t>();
    if (!p_ch || !p_real) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetChannelsPlaying(h, p_ch, p_real);
    if (r == FMOD_OK) {
        if (channels) *channels = ReadVal(p_ch);
        if (realchannels) *realchannels = ReadVal(p_real);
    }
    return static_cast<FMOD_RESULT>(r);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_System_GetCPUUsage(FMOD_SYSTEM *system,
                                          FMOD_CPU_USAGE *usage) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!usage) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_u = scope.alloc<faux_wire_cpu_usage>();
    if (!p_u) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetCPUUsage(h, p_u);
    if (r == FMOD_OK) {
        faux_wire_cpu_usage u = ReadVal(p_u);
        memset(usage, 0, sizeof(*usage));
        usage->dsp = u.dsp;
        usage->stream = u.stream;
        usage->geometry = u.geometry;
        usage->update = u.update;
        usage->convolution1 = u.convolution1;
        usage->convolution2 = u.convolution2;
    }
    return static_cast<FMOD_RESULT>(r);
}
#else
FMOD_RESULT F_API FMOD_System_GetCPUUsage(FMOD_SYSTEM *system, float *dsp,
                                          float *stream, float *geometry,
                                          float *update, float *total) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_u = scope.alloc<faux_wire_cpu_usage>();
    if (!p_u) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetCPUUsage(h, p_u);
    if (r == FMOD_OK) {
        faux_wire_cpu_usage u = ReadVal(p_u);
        if (dsp) *dsp = u.dsp;
        if (stream) *stream = u.stream;
        if (geometry) *geometry = u.geometry;
        if (update) *update = u.update;
        if (total) *total = u.dsp + u.stream + u.geometry + u.update;
    }
    return static_cast<FMOD_RESULT>(r);
}
#endif

FMOD_RESULT F_API FMOD_System_CreateChannelGroup(
    FMOD_SYSTEM *system, const char *name, FMOD_CHANNELGROUP **channelgroup) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!channelgroup) return FMOD_ERR_INVALID_PARAM;
    *channelgroup = nullptr;

    ApiScope scope;
    auto g_name = scope.dup_str(name ? name : "");
    auto p_out  = scope.alloc<GuestHandle<FMOD_CHANNELGROUP>>();
    if (!g_name || !p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_CreateChannelGroup(h, g_name, p_out);
    if (r == FMOD_OK) {
        *channelgroup = ReadVal(p_out).to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_GetMasterChannelGroup(
    FMOD_SYSTEM *system, FMOD_CHANNELGROUP **channelgroup) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!channelgroup) return FMOD_ERR_INVALID_PARAM;
    *channelgroup = nullptr;

    ApiScope scope;
    auto p_out = scope.alloc<GuestHandle<FMOD_CHANNELGROUP>>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetMasterChannelGroup(h, p_out);
    if (r == FMOD_OK) {
        *channelgroup = ReadVal(p_out).to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_GetMasterSoundGroup(
    FMOD_SYSTEM *system, FMOD_SOUNDGROUP **soundgroup) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!soundgroup) return FMOD_ERR_INVALID_PARAM;
    *soundgroup = nullptr;

    ApiScope scope;
    auto p_out = scope.alloc<GuestHandle<FMOD_SOUNDGROUP>>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetMasterSoundGroup(h, p_out);
    if (r == FMOD_OK) {
        *soundgroup = ReadVal(p_out).to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_GetChannel(FMOD_SYSTEM *system, int channelid,
                                         FMOD_CHANNEL **channel) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!channel) return FMOD_ERR_INVALID_PARAM;
    *channel = nullptr;

    ApiScope scope;
    auto p_out = scope.alloc<GuestHandle<FMOD_CHANNEL>>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_GetChannel(h, static_cast<int32_t>(channelid), p_out);
    if (r == FMOD_OK) {
        *channel = ReadVal(p_out).to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_PlaySound(FMOD_SYSTEM *system, FMOD_SOUND *sound,
                                        FMOD_CHANNELGROUP *channelgroup,
                                        FMOD_BOOL paused,
                                        FMOD_CHANNEL **channel) {
    GuestHandle<FMOD_SYSTEM> h;
    GuestHandle<FMOD_SOUND> sh;
    GuestHandle<FMOD_CHANNELGROUP> gh;
    if (!GuestHandle<FMOD_SYSTEM>::from_host(system, h) || !h ||
        !GuestHandle<FMOD_SOUND>::from_host(sound, sh) ||
        !GuestHandle<FMOD_CHANNELGROUP>::from_host(channelgroup, gh)) {
        return FMOD_ERR_INVALID_HANDLE;
    }

    ApiScope scope;
    auto p_out = scope.alloc<GuestHandle<FMOD_CHANNEL>>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::System_PlaySound(h, sh, gh, static_cast<int32_t>(paused), p_out);
    if (r == FMOD_OK && channel) {
        *channel = ReadVal(p_out).to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_GetOutputHandle(FMOD_SYSTEM *system,
                                              void **handle) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (handle) *handle = nullptr;
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_System_LockDSP(FMOD_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    /* Hold g_api_lock across LockDSP..UnlockDSP so no other host thread enters
     * the guest and deadlocks against FMOD's internal DSP lock. */
    AcquireApiLock();
    int32_t r;
    {
        ApiScope scope;
        r = wire::System_LockDSP(h);
    }
    if (r == FMOD_OK) {
        OnDspLockAcquired();
    } else {
        ReleaseApiLock();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_UnlockDSP(FMOD_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    int32_t r;
    bool should_release = false;
    {
        ApiScope scope;
        r = wire::System_UnlockDSP(h);
        if (r == FMOD_OK) {
            should_release = OnDspLockReleased();
        }
    }
    if (should_release) {
        ReleaseApiLock();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_System_SetUserData(FMOD_SYSTEM *system, void *userdata) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectSetUserData(h, userdata);
}

FMOD_RESULT F_API FMOD_System_GetUserData(FMOD_SYSTEM *system,
                                          void **userdata) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectGetUserData(h, userdata);
}

/* Host output plugin registration */
FMOD_RESULT F_API FMOD_System_RegisterOutput(
    FMOD_SYSTEM *system, const FMOD_OUTPUT_DESCRIPTION *description,
    unsigned int *handle) {
    UNUSED(system);
    return RegisterHostOutput(description, handle);
}

FMOD_RESULT F_API FMOD_System_SetOutputByPlugin(FMOD_SYSTEM *system,
                                                unsigned int handle) {
    UNUSED(system);
    return SetHostOutputByPlugin(handle);
}

FMOD_RESULT F_API FMOD_System_GetOutputByPlugin(FMOD_SYSTEM *system,
                                                unsigned int *handle) {
    UNUSED(system);
    return GetHostOutputByPlugin(handle);
}

/* Explicit boundary rejects */
FMOD_RESULT F_API FMOD_System_CreateSound(FMOD_SYSTEM *system,
                                          const char *name_or_data,
                                          FMOD_MODE mode,
                                          FMOD_CREATESOUNDEXINFO *exinfo,
                                          FMOD_SOUND **sound) {
    UNUSED(system, name_or_data, mode, exinfo, sound);
    return Reject("FMOD_System_CreateSound",
                  "FMOD_CREATESOUNDEXINFO carries native pointers/callbacks");
}

FMOD_RESULT F_API FMOD_System_CreateStream(FMOD_SYSTEM *system,
                                           const char *name_or_data,
                                           FMOD_MODE mode,
                                           FMOD_CREATESOUNDEXINFO *exinfo,
                                           FMOD_SOUND **sound) {
    UNUSED(system, name_or_data, mode, exinfo, sound);
    return Reject("FMOD_System_CreateStream",
                  "FMOD_CREATESOUNDEXINFO carries native pointers/callbacks");
}

FMOD_RESULT F_API FMOD_System_SetFileSystem(
    FMOD_SYSTEM *system, FMOD_FILE_OPEN_CALLBACK useropen,
    FMOD_FILE_CLOSE_CALLBACK userclose, FMOD_FILE_READ_CALLBACK userread,
    FMOD_FILE_SEEK_CALLBACK userseek, FMOD_FILE_ASYNCREAD_CALLBACK userasyncread,
    FMOD_FILE_ASYNCCANCEL_CALLBACK userasynccancel, int blockalign) {
    UNUSED(system, useropen, userclose, userread,
           userseek, userasyncread, userasynccancel, blockalign);
    return Reject("FMOD_System_SetFileSystem", "native file callbacks");
}

FMOD_RESULT F_API FMOD_System_AttachFileSystem(
    FMOD_SYSTEM *system, FMOD_FILE_OPEN_CALLBACK useropen,
    FMOD_FILE_CLOSE_CALLBACK userclose, FMOD_FILE_READ_CALLBACK userread,
    FMOD_FILE_SEEK_CALLBACK userseek) {
    UNUSED(system, useropen, userclose, userread, userseek);
    return Reject("FMOD_System_AttachFileSystem", "native file callbacks");
}

FMOD_RESULT F_API FMOD_System_SetCallback(FMOD_SYSTEM *system,
                                          FMOD_SYSTEM_CALLBACK callback,
                                          FMOD_SYSTEM_CALLBACK_TYPE callbackmask) {
    UNUSED(system, callback, callbackmask);
    return Reject("FMOD_System_SetCallback", "native function pointer callback");
}

FMOD_RESULT F_API FMOD_System_GetAdvancedSettings(
    FMOD_SYSTEM *system, FMOD_ADVANCEDSETTINGS *settings) {
    UNUSED(system, settings);
    return Reject("FMOD_System_GetAdvancedSettings",
                  "FMOD_ADVANCEDSETTINGS contains native pointers");
}

FMOD_RESULT F_API FMOD_System_SetAdvancedSettings(
    FMOD_SYSTEM *system, FMOD_ADVANCEDSETTINGS *settings) {
    UNUSED(system, settings);
    return Reject("FMOD_System_SetAdvancedSettings",
                  "FMOD_ADVANCEDSETTINGS contains native pointers");
}

/* ------------------------------------------------------------------ */
/* Core ChannelGroup & Channel                                        */
/* ------------------------------------------------------------------ */

FMOD_RESULT F_API FMOD_ChannelGroup_Release(FMOD_CHANNELGROUP *channelgroup) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    ReclaimObjectUserData(h);

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::ChannelGroup_Release(h));
}

FMOD_RESULT F_API FMOD_ChannelGroup_Stop(FMOD_CHANNELGROUP *channelgroup) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::ChannelGroup_Stop(h));
}

FMOD_RESULT F_API FMOD_ChannelGroup_SetPaused(FMOD_CHANNELGROUP *channelgroup,
                                              FMOD_BOOL paused) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::ChannelGroup_SetPaused(h, static_cast<int32_t>(paused)));
}

FMOD_RESULT F_API FMOD_ChannelGroup_GetPaused(FMOD_CHANNELGROUP *channelgroup,
                                              FMOD_BOOL *paused) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<int32_t>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::ChannelGroup_GetPaused(h, p_v);
    if (r == FMOD_OK && paused) *paused = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_ChannelGroup_SetVolume(FMOD_CHANNELGROUP *channelgroup,
                                              float volume) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::ChannelGroup_SetVolume(h, volume));
}

FMOD_RESULT F_API FMOD_ChannelGroup_GetVolume(FMOD_CHANNELGROUP *channelgroup,
                                              float *volume) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<float>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::ChannelGroup_GetVolume(h, p_v);
    if (r == FMOD_OK && volume) *volume = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_ChannelGroup_SetPitch(FMOD_CHANNELGROUP *channelgroup,
                                             float pitch) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::ChannelGroup_SetPitch(h, pitch));
}

FMOD_RESULT F_API FMOD_ChannelGroup_GetPitch(FMOD_CHANNELGROUP *channelgroup,
                                             float *pitch) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<float>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::ChannelGroup_GetPitch(h, p_v);
    if (r == FMOD_OK && pitch) *pitch = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_ChannelGroup_SetMute(FMOD_CHANNELGROUP *channelgroup,
                                            FMOD_BOOL mute) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::ChannelGroup_SetMute(h, static_cast<int32_t>(mute)));
}

FMOD_RESULT F_API FMOD_ChannelGroup_GetMute(FMOD_CHANNELGROUP *channelgroup,
                                            FMOD_BOOL *mute) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<int32_t>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::ChannelGroup_GetMute(h, p_v);
    if (r == FMOD_OK && mute) *mute = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_ChannelGroup_IsPlaying(FMOD_CHANNELGROUP *channelgroup,
                                              FMOD_BOOL *isplaying) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<int32_t>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::ChannelGroup_IsPlaying(h, p_v);
    if (r == FMOD_OK && isplaying) *isplaying = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_ChannelGroup_SetUserData(FMOD_CHANNELGROUP *channelgroup,
                                                void *userdata) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectSetUserData(h, userdata);
}

FMOD_RESULT F_API FMOD_ChannelGroup_GetUserData(FMOD_CHANNELGROUP *channelgroup,
                                                void **userdata) {
    auto h = RequireHandle(channelgroup);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectGetUserData(h, userdata);
}

FMOD_RESULT F_API FMOD_Channel_Stop(FMOD_CHANNEL *channel) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::Channel_Stop(h));
}

FMOD_RESULT F_API FMOD_Channel_SetPaused(FMOD_CHANNEL *channel,
                                         FMOD_BOOL paused) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::Channel_SetPaused(h, static_cast<int32_t>(paused)));
}

FMOD_RESULT F_API FMOD_Channel_GetPaused(FMOD_CHANNEL *channel,
                                         FMOD_BOOL *paused) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<int32_t>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::Channel_GetPaused(h, p_v);
    if (r == FMOD_OK && paused) *paused = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Channel_SetVolume(FMOD_CHANNEL *channel, float volume) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::Channel_SetVolume(h, volume));
}

FMOD_RESULT F_API FMOD_Channel_GetVolume(FMOD_CHANNEL *channel, float *volume) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<float>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::Channel_GetVolume(h, p_v);
    if (r == FMOD_OK && volume) *volume = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Channel_SetPitch(FMOD_CHANNEL *channel, float pitch) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::Channel_SetPitch(h, pitch));
}

FMOD_RESULT F_API FMOD_Channel_GetPitch(FMOD_CHANNEL *channel, float *pitch) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<float>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::Channel_GetPitch(h, p_v);
    if (r == FMOD_OK && pitch) *pitch = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Channel_SetMute(FMOD_CHANNEL *channel, FMOD_BOOL mute) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::Channel_SetMute(h, static_cast<int32_t>(mute)));
}

FMOD_RESULT F_API FMOD_Channel_GetMute(FMOD_CHANNEL *channel, FMOD_BOOL *mute) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<int32_t>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::Channel_GetMute(h, p_v);
    if (r == FMOD_OK && mute) *mute = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Channel_IsPlaying(FMOD_CHANNEL *channel,
                                         FMOD_BOOL *isplaying) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<int32_t>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire::Channel_IsPlaying(h, p_v);
    if (r == FMOD_OK && isplaying) *isplaying = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Channel_SetUserData(FMOD_CHANNEL *channel,
                                           void *userdata) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectSetUserData(h, userdata);
}

FMOD_RESULT F_API FMOD_Channel_GetUserData(FMOD_CHANNEL *channel,
                                           void **userdata) {
    auto h = RequireHandle(channel);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectGetUserData(h, userdata);
}

/* Single canonical Core symbol list shared by FMOD5_* aliases & g_core_syms */
#define FAUX_CORE_SUBS(X)                                                       \
    X(Memory_Initialize) X(Memory_GetStats) X(Debug_Initialize)                 \
    X(File_SetDiskBusy) X(File_GetDiskBusy)                                     \
    X(System_Create) X(System_Release) X(System_Init) X(System_Close)           \
    X(System_Update) X(System_SetOutput) X(System_GetOutput)                    \
    X(System_GetNumDrivers) X(System_GetDriverInfo) X(System_SetDriver)         \
    X(System_GetDriver) X(System_SetSoftwareChannels)                           \
    X(System_GetSoftwareChannels) X(System_SetSoftwareFormat)                   \
    X(System_GetSoftwareFormat) X(System_SetDSPBufferSize)                      \
    X(System_GetDSPBufferSize) X(System_GetVersion) X(System_Set3DSettings)     \
    X(System_Get3DSettings) X(System_MixerSuspend) X(System_MixerResume)        \
    X(System_GetChannelsPlaying) X(System_GetCPUUsage)                          \
    X(System_CreateChannelGroup) X(System_GetMasterChannelGroup)                \
    X(System_GetMasterSoundGroup) X(System_GetChannel) X(System_PlaySound)      \
    X(System_GetOutputHandle) X(System_LockDSP) X(System_UnlockDSP)             \
    X(System_SetUserData) X(System_GetUserData) X(System_CreateSound)           \
    X(System_CreateStream) X(System_SetFileSystem) X(System_AttachFileSystem)   \
    X(System_SetCallback) X(System_GetAdvancedSettings)                         \
    X(System_SetAdvancedSettings) X(System_RegisterOutput)                      \
    X(System_SetOutputByPlugin) X(System_GetOutputByPlugin)                     \
    X(ChannelGroup_Release) X(ChannelGroup_Stop) X(ChannelGroup_SetPaused)      \
    X(ChannelGroup_GetPaused) X(ChannelGroup_SetVolume)                         \
    X(ChannelGroup_GetVolume) X(ChannelGroup_SetPitch) X(ChannelGroup_GetPitch) \
    X(ChannelGroup_SetMute) X(ChannelGroup_GetMute) X(ChannelGroup_IsPlaying)   \
    X(ChannelGroup_SetUserData) X(ChannelGroup_GetUserData)                     \
    X(Channel_Stop) X(Channel_SetPaused) X(Channel_GetPaused)                   \
    X(Channel_SetVolume) X(Channel_GetVolume) X(Channel_SetPitch)               \
    X(Channel_GetPitch) X(Channel_SetMute) X(Channel_GetMute)                   \
    X(Channel_IsPlaying) X(Channel_SetUserData) X(Channel_GetUserData)

/* ------------------------------------------------------------------ */
/* FMOD 2.x FMOD5_* C# P/Invoke aliases                               */
/* ------------------------------------------------------------------ */
#if FMOD_VERSION >= 0x00020000
#define FAUX_FMOD5_ALIAS(sub) \
    extern __typeof(FMOD_##sub) FMOD5_##sub \
        __attribute__((alias("FMOD_" #sub), visibility("default"), nothrow));

FAUX_CORE_SUBS(FAUX_FMOD5_ALIAS)
FAUX_FMOD5_ALIAS(Thread_SetAttributes)
#undef FAUX_FMOD5_ALIAS
#endif

} // extern "C"

/* ------------------------------------------------------------------ */
/* C++ FMOD::System / ChannelControl / ChannelGroup exports           */
/* ------------------------------------------------------------------ */

namespace FMOD {

#define CORE_FWD_M(Cls, meth, CMethod, arity) \
    FAUX_CPP_FWD_M(Cls, meth, FMOD_##Cls##_##CMethod, arity)

CORE_FWD_M(System, release,               Release,               0)
CORE_FWD_M(System, setOutput,             SetOutput,             1)
CORE_FWD_M(System, getOutput,             GetOutput,             1)
CORE_FWD_M(System, getNumDrivers,         GetNumDrivers,         1)
CORE_FWD_M(System, getDriverInfo,         GetDriverInfo,         7)
CORE_FWD_M(System, setDriver,             SetDriver,             1)
CORE_FWD_M(System, getDriver,             GetDriver,             1)
CORE_FWD_M(System, setSoftwareChannels,   SetSoftwareChannels,   1)
CORE_FWD_M(System, getSoftwareChannels,   GetSoftwareChannels,   1)
CORE_FWD_M(System, setSoftwareFormat,     SetSoftwareFormat,     3)
CORE_FWD_M(System, getSoftwareFormat,     GetSoftwareFormat,     3)
CORE_FWD_M(System, setDSPBufferSize,      SetDSPBufferSize,      2)
CORE_FWD_M(System, getDSPBufferSize,      GetDSPBufferSize,      2)
CORE_FWD_M(System, setFileSystem,         SetFileSystem,         7)
CORE_FWD_M(System, attachFileSystem,      AttachFileSystem,      4)
CORE_FWD_M(System, setAdvancedSettings,   SetAdvancedSettings,   1)
CORE_FWD_M(System, getAdvancedSettings,   GetAdvancedSettings,   1)
CORE_FWD_M(System, setCallback,           SetCallback,           2)
CORE_FWD_M(System, setOutputByPlugin,     SetOutputByPlugin,     1)
CORE_FWD_M(System, getOutputByPlugin,     GetOutputByPlugin,     1)
CORE_FWD_M(System, registerOutput,        RegisterOutput,        2)
CORE_FWD_M(System, init,                  Init,                  3)
CORE_FWD_M(System, close,                 Close,                 0)
CORE_FWD_M(System, update,                Update,                0)
CORE_FWD_M(System, set3DSettings,         Set3DSettings,         3)
CORE_FWD_M(System, get3DSettings,         Get3DSettings,         3)
CORE_FWD_M(System, mixerSuspend,          MixerSuspend,          0)
CORE_FWD_M(System, mixerResume,           MixerResume,           0)
#if FMOD_VERSION >= 0x00020300
CORE_FWD_M(System, getVersion,            GetVersion,            2)
#else
CORE_FWD_M(System, getVersion,            GetVersion,            1)
#endif
CORE_FWD_M(System, getOutputHandle,       GetOutputHandle,       1)
CORE_FWD_M(System, getChannelsPlaying,    GetChannelsPlaying,    2)
#if FMOD_VERSION >= 0x00020000
CORE_FWD_M(System, getCPUUsage,           GetCPUUsage,           1)
#else
CORE_FWD_M(System, getCPUUsage,           GetCPUUsage,           5)
#endif
CORE_FWD_M(System, createSound,           CreateSound,           4)
CORE_FWD_M(System, createStream,          CreateStream,          4)
CORE_FWD_M(System, createChannelGroup,    CreateChannelGroup,    2)
CORE_FWD_M(System, playSound,             PlaySound,             4)
CORE_FWD_M(System, getChannel,            GetChannel,            2)
CORE_FWD_M(System, getMasterChannelGroup, GetMasterChannelGroup, 1)
CORE_FWD_M(System, getMasterSoundGroup,   GetMasterSoundGroup,   1)
CORE_FWD_M(System, lockDSP,               LockDSP,               0)
CORE_FWD_M(System, unlockDSP,             UnlockDSP,             0)
CORE_FWD_M(System, setUserData,           SetUserData,           1)
CORE_FWD_M(System, getUserData,           GetUserData,           1)

/* ChannelControl & ChannelGroup essential C++ methods */
FAUX_CPP_FWD_CC_0(stop,        FMOD_ChannelGroup_Stop)
FAUX_CPP_FWD_CC_1(setPaused,   FMOD_ChannelGroup_SetPaused)
FAUX_CPP_FWD_CC_1(getPaused,   FMOD_ChannelGroup_GetPaused)
FAUX_CPP_FWD_CC_1(setVolume,   FMOD_ChannelGroup_SetVolume)
FAUX_CPP_FWD_CC_1(getVolume,   FMOD_ChannelGroup_GetVolume)
FAUX_CPP_FWD_CC_1(setPitch,    FMOD_ChannelGroup_SetPitch)
FAUX_CPP_FWD_CC_1(getPitch,    FMOD_ChannelGroup_GetPitch)
FAUX_CPP_FWD_CC_1(setMute,     FMOD_ChannelGroup_SetMute)
FAUX_CPP_FWD_CC_1(getMute,     FMOD_ChannelGroup_GetMute)
FAUX_CPP_FWD_CC_1(isPlaying,   FMOD_ChannelGroup_IsPlaying)
FAUX_CPP_FWD_CC_1(setUserData, FMOD_ChannelGroup_SetUserData)
FAUX_CPP_FWD_CC_1(getUserData, FMOD_ChannelGroup_GetUserData)

CORE_FWD_M(ChannelGroup, release, Release, 0)

#undef CORE_FWD_M

} // namespace FMOD

/* ------------------------------------------------------------------ */
/* Core Symbol Lookup Table                                           */
/* ------------------------------------------------------------------ */

namespace faux {

static const SymEntry g_core_syms[] = {
#define FAUX_SYM_FMOD(sub)  { "FMOD_" #sub,  reinterpret_cast<void *>(FMOD_##sub) },
#define FAUX_SYM_FMOD5(sub) { "FMOD5_" #sub, reinterpret_cast<void *>(FMOD5_##sub) },
    FAUX_CORE_SUBS(FAUX_SYM_FMOD)
#if FMOD_VERSION >= 0x00020000
    FAUX_SYM_FMOD(Thread_SetAttributes)
    FAUX_CORE_SUBS(FAUX_SYM_FMOD5)
    FAUX_SYM_FMOD5(Thread_SetAttributes)
#endif
#undef FAUX_SYM_FMOD
#undef FAUX_SYM_FMOD5
};

#undef FAUX_CORE_SUBS

std::span<const SymEntry> TableCore() { return g_core_syms; }

} // namespace faux
