/* core_internal.hpp - internal interfaces shared across src/core/ and src/abi/.
 * SPDX-License-Identifier: MIT
 */
#ifndef FAUXMOD_CORE_INTERNAL_HPP
#define FAUXMOD_CORE_INTERNAL_HPP

#include <stddef.h>
#include <stdint.h>

#include <span>

#include <fmod_common.h>
#include <fmod_output.h>

#include "boundary.hpp"
#include "wire_host.hpp"

struct FMOD_STUDIO_PARAMETERINSTANCE;

namespace faux {

enum LogLevel : int {
    kLogError = 0,
    kLogWarn  = 1,
    kLogInfo  = 2,
    kLogDebug = 3
};

void Log(int level, const char* fmt, ...);
void SetLastError(const char* fmt, ...);
const char* GetLastError();
int GetErrorCount();
FMOD_RESULT Reject(const char* func, const char* what);
void SetDebugCallback(void* cb, uint32_t flags, int mode);

/* Runtime / Guest instance state */
struct RuntimeStats {
    uint64_t guest_calls;
    uint64_t pcm_bytes_out;
    uint64_t pcm_bytes_dropped;
    uint64_t mixed_frames;
    uint32_t guest_sdk_version;
    bool guest_has_threads;
    bool system_initialized;
};

RuntimeStats GetRuntimeStats();
uint32_t GuestSdkVersion();
bool GuestHasThreads();
bool IsRuntimeActive();

void RecordCoreSystem(GuestHandle<FMOD_SYSTEM> core);
void RecordStudioSystem(GuestHandle<FMOD_STUDIO_SYSTEM> studio);
GuestHandle<FMOD_SYSTEM> CurrentCoreSystem();
GuestHandle<FMOD_STUDIO_SYSTEM> CurrentStudioSystem();

/* Negotiates Host sink/plugin, attaches Guest MIX_DIRECT driver, runs Init,
 * and starts either Guest mixer pthread (threaded) or Host puller (single). */
FMOD_RESULT PrepareGuestDriver(GuestHandle<FMOD_SYSTEM> core);
void ActivateSystemAudio(GuestHandle<FMOD_SYSTEM> core);
void DeactivateSystemAudio();

/* DSP lock cross-call g_api_lock hold tracking */
void OnDspLockAcquired();
bool OnDspLockReleased();
void ReleaseDspLockHold();

/* Generation-counted UserData token (32-bit value stored on Guest FMOD objects) */
struct UserDataToken {
    uint16_t idx;
    uint16_t gen;

    constexpr bool empty() const { return idx == 0 && gen == 0; }
    constexpr uint32_t raw() const { return (static_cast<uint32_t>(gen) << 16) | idx; }
    static constexpr UserDataToken from_raw(uint32_t r)
    {
        return { static_cast<uint16_t>(r), static_cast<uint16_t>(r >> 16) };
    }
};
static_assert(sizeof(UserDataToken) == 4);

/* Generation-counted UserData slot table primitives (runtime.cpp) */
bool UserDataUpdateSlot(UserDataToken tok, void* host_userdata);
UserDataToken UserDataAllocSlot(void* host_userdata);
void* UserDataLookupSlot(UserDataToken tok);
void UserDataFreeSlot(UserDataToken tok);

/* Per-class typed wire ops for Guest-stored 32-bit userdata tokens */
template <typename Tag>
struct UserDataWireOps;
template <>
struct UserDataWireOps<FMOD_SYSTEM> {
    static constexpr auto get = wire::System_GetUserData;
    static constexpr auto set = wire::System_SetUserData;
};
template <>
struct UserDataWireOps<FMOD_CHANNEL> {
    static constexpr auto get = wire::Channel_GetUserData;
    static constexpr auto set = wire::Channel_SetUserData;
};
template <>
struct UserDataWireOps<FMOD_CHANNELGROUP> {
    static constexpr auto get = wire::ChannelGroup_GetUserData;
    static constexpr auto set = wire::ChannelGroup_SetUserData;
};
template <>
struct UserDataWireOps<FMOD_STUDIO_SYSTEM> {
    static constexpr auto get = wire::Studio_System_GetUserData;
    static constexpr auto set = wire::Studio_System_SetUserData;
};
template <>
struct UserDataWireOps<FMOD_STUDIO_BANK> {
    static constexpr auto get = wire::Studio_Bank_GetUserData;
    static constexpr auto set = wire::Studio_Bank_SetUserData;
};
template <>
struct UserDataWireOps<FMOD_STUDIO_EVENTDESCRIPTION> {
    static constexpr auto get = wire::Studio_EventDescription_GetUserData;
    static constexpr auto set = wire::Studio_EventDescription_SetUserData;
};
template <>
struct UserDataWireOps<FMOD_STUDIO_EVENTINSTANCE> {
    static constexpr auto get = wire::Studio_EventInstance_GetUserData;
    static constexpr auto set = wire::Studio_EventInstance_SetUserData;
};

template <typename Tag>
inline FMOD_RESULT ObjectSetUserData(GuestHandle<Tag> h, void* host_userdata)
{
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    ApiScope scope;
    auto p_old = scope.alloc<uint32_t>();
    if (!p_old) return FMOD_ERR_MEMORY;

    int32_t gr = UserDataWireOps<Tag>::get(h, p_old);
    if (gr != FMOD_OK) return static_cast<FMOD_RESULT>(gr);
    UserDataToken old_tok = UserDataToken::from_raw(ReadVal(p_old));

    if (host_userdata == nullptr) {
        if (!old_tok.empty()) UserDataFreeSlot(old_tok);
        return static_cast<FMOD_RESULT>(UserDataWireOps<Tag>::set(h, 0u));
    }

    if (!old_tok.empty() && UserDataUpdateSlot(old_tok, host_userdata)) {
        return FMOD_OK;
    }

    UserDataToken new_tok = UserDataAllocSlot(host_userdata);
    if (new_tok.empty()) return FMOD_ERR_MEMORY;

    int32_t sr = UserDataWireOps<Tag>::set(h, new_tok.raw());
    if (sr != FMOD_OK) {
        UserDataFreeSlot(new_tok);
        return static_cast<FMOD_RESULT>(sr);
    }
    return FMOD_OK;
}

template <typename Tag>
inline FMOD_RESULT ObjectGetUserData(GuestHandle<Tag> h, void** out_userdata)
{
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!out_userdata) return FMOD_ERR_INVALID_PARAM;
    *out_userdata = nullptr;

    ApiScope scope;
    auto p_tok = scope.alloc<uint32_t>();
    if (!p_tok) return FMOD_ERR_MEMORY;

    int32_t gr = UserDataWireOps<Tag>::get(h, p_tok);
    if (gr != FMOD_OK) return static_cast<FMOD_RESULT>(gr);

    UserDataToken tok = UserDataToken::from_raw(ReadVal(p_tok));
    if (!tok.empty()) *out_userdata = UserDataLookupSlot(tok);
    return FMOD_OK;
}

template <typename Tag>
inline void ReclaimObjectUserData(GuestHandle<Tag> h)
{
    if (!h || !IsRuntimeActive()) return;
    ApiScope scope;
    auto p_tok = scope.alloc<uint32_t>();
    if (!p_tok) return;
    if (UserDataWireOps<Tag>::get(h, p_tok) == FMOD_OK) {
        UserDataToken tok = UserDataToken::from_raw(ReadVal(p_tok));
        if (!tok.empty()) {
            UserDataFreeSlot(tok);
            UserDataWireOps<Tag>::set(h, 0u);
        }
    }
}

/* Host-side fallback userdata for Bus (no native Guest userdata API) */
void AuxUserDataSet(GuestHandle<FMOD_STUDIO_BUS> bus, void* host_userdata);
void* AuxUserDataGet(GuestHandle<FMOD_STUDIO_BUS> bus);

/* Bank LOAD_MEMORY_POINT Guest buffer ownership table */
void TrackBankMemory(GuestHandle<FMOD_STUDIO_BANK> bank, GuestPtr<uint8_t> guest_buf);
bool HasBankMemory(GuestHandle<FMOD_STUDIO_BANK> bank);
bool HasAnyBankMemory();
void ReleaseBankMemory(GuestHandle<FMOD_STUDIO_BANK> bank);
void ReleaseAllBankMemory();

/* Synthetic ParameterInstance handles for the 1.10 Host ABI (either Guest) */
struct SynthParamEntry {
    GuestHandle<FMOD_STUDIO_EVENTINSTANCE> event_inst {};
    faux_wire_param_id id {};
    int32_t index = 0;
};

FMOD_STUDIO_PARAMETERINSTANCE* AllocSynthParam(
    GuestHandle<FMOD_STUDIO_EVENTINSTANCE> event_inst, const faux_wire_param_desc& pd
);
const SynthParamEntry* LookupSynthParam(const FMOD_STUDIO_PARAMETERINSTANCE* host_handle);
void ReclaimSynthParams(GuestHandle<FMOD_STUDIO_EVENTINSTANCE> event_inst);

/* WASI preview1 & Host filesystem helpers */
void WasiRegister();
void WasiReset();
const char* FsRoot();
uint32_t FsRootLen();
bool FsWritable();
int ReadHostFileAll(const char* path, void** out_buf, uint32_t* out_len);

/* Audio ring, demand puller, and host output plugin driver */
void AudioResetRing(
    uint32_t ring_bytes, fauxmod_sink* custom_sink, int sink_high_water_bytes
);
int AudioOpenSink(
    int* rate, int* channels, int* wire_format, int dsp_buf_len, int dsp_num_bufs
);
void AudioCloseSink();
void AudioStartPulling(bool guest_threaded, uint32_t block_frames);
void AudioStopPulling();
int32_t AudioWaitForDemand(uint32_t max_frames);
uint32_t AudioPushPcm(const void* data, uint32_t bytes);
void AudioDrainToSink();
uint64_t AudioPcmBytesOut();
uint64_t AudioPcmBytesDropped();
uint64_t AudioMixedFrames();

#ifdef FAUXMOD_DIAG
struct AudioDiagStats {
    uint64_t pcm_bytes_out;
    uint64_t pcm_bytes_dropped;
    uint64_t pcm_underrun_bytes;
    uint64_t mixed_frames;
    uint32_t ring_used;
    uint32_t ring_cap;
};

struct WasiDiagStats {
    uint64_t read_calls;
    uint64_t read_bytes;
    uint64_t host_reads;
    uint64_t buffer_fills;
    uint64_t buffered_bytes;
    uint64_t seeks;
};

AudioDiagStats GetAudioDiagStats();
WasiDiagStats GetWasiDiagStats();
#endif

/* Host output plugin registration and driver selection */
void AudioClearOutputPlugins();
void ClearActiveHostOutputPlugin();
FMOD_RESULT RegisterHostOutput(const FMOD_OUTPUT_DESCRIPTION* desc, unsigned int* handle);
FMOD_RESULT SetHostOutputByPlugin(unsigned int handle);
FMOD_RESULT GetHostOutputByPlugin(unsigned int* handle);
bool HasHostOutputPlugin();
FMOD_RESULT HostOutputGetHandle(void** handle);
FMOD_RESULT HostOutputGetNumDrivers(int* numdrivers);
FMOD_RESULT HostOutputGetDriverInfo(
    int id, char* name, int namelen, FMOD_GUID* guid, int* systemrate,
    FMOD_SPEAKERMODE* speakermode, int* speakermodechannels
);
FMOD_RESULT HostOutputSetDriver(int driver);
FMOD_RESULT HostOutputGetDriver(int* driver);

} // namespace faux

#endif /* FAUXMOD_CORE_INTERNAL_HPP */
