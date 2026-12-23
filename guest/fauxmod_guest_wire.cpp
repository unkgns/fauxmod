/* fauxmod_guest_wire.cpp - C++20 canonical wire adapter compiled inside WASM guest.
 *
 * Includes the vendor <fmod.h> and <fmod_studio.h> matching the archive being
 * linked (1.10, 2.02, 2.03, or 2.04) and exposes the 201 extern "C" faux_wire_*
 * entry points declared in include/fauxmod_wire_ops.def.
 *
 * SPDX-License-Identifier: Zlib
 */
#include <fmod.h>
#include <fmod_studio.h>
#include <stdbool.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <tuple>
#include <type_traits>
#include <utility>

#include "../include/fauxmod_wire_sig.hpp"

static_assert(sizeof(FMOD_GUID) == sizeof(faux_wire_guid), "FMOD_GUID layout");
static_assert(sizeof(FMOD_VECTOR) == sizeof(faux_wire_vec3), "FMOD_VECTOR layout");
static_assert(
    sizeof(FMOD_3D_ATTRIBUTES) == sizeof(faux_wire_3d_attributes),
    "FMOD_3D_ATTRIBUTES layout"
);
static_assert(
    sizeof(FMOD_STUDIO_BUFFER_USAGE) == sizeof(faux_wire_buffer_usage),
    "FMOD_STUDIO_BUFFER_USAGE layout"
);

/* Driver helpers from fauxmod_guest_driver.cpp */
extern "C" {
FMOD_RESULT faux_guest_drv_prepare(
    FMOD_SYSTEM* core, int32_t rate, int32_t channels, int32_t wire_fmt,
    uint32_t dsp_buf_len, int32_t dsp_num_bufs
);
FMOD_RESULT faux_guest_drv_mix(void* dst_pcm, uint32_t frames);
int32_t faux_guest_drv_start_thread(uint32_t max_frames);
void faux_guest_drv_stop_thread(void);
}

namespace {

template <typename... Args>
constexpr void Unused(const Args&...) noexcept
{}

#define UNUSED(...) Unused(__VA_ARGS__)

using namespace faux::wire::sig;

/* ------------------------------------------------------------------ */
/* Guest type-family mapping for include/fauxmod_wire_ops.def         */
/* ------------------------------------------------------------------ */

// clang-format off
template <typename T>   struct GuestArg                 { using type = T; };
template <typename Tag> struct GuestArg<Handle<Tag>>    { using type = Tag*; };
template <typename Tag> struct GuestArg<HandlePtr<Tag>> { using type = Tag**; };
template <typename T>   struct GuestArg<Ptr<T>>         { using type = T*; };
template <typename T>   struct GuestArg<CPtr<T>>        { using type = const T*; };
template <typename T> using GuestArg_t = typename GuestArg<T>::type;

template <typename R> struct GuestRet;
template <> struct GuestRet<WireResult> { using type = int32_t; };
template <> struct GuestRet<WireBool>   { using type = int32_t; };
template <> struct GuestRet<WireVoid>   { using type = void; };
template <typename R> using GuestRet_t = typename GuestRet<R>::type;
// clang-format on

template <typename WireSig>
struct WireTrait;
template <typename RetKind, typename... WArgs>
struct WireTrait<RetKind(WArgs...)> {
    using Ret                      = GuestRet_t<RetKind>;
    using FnType                   = Ret(GuestArg_t<WArgs>...);
    using ArgsTuple                = std::tuple<GuestArg_t<WArgs>...>;
    static constexpr size_t kArity = sizeof...(WArgs);
    template <size_t I>
    using Arg = std::tuple_element_t<I, ArgsTuple>;
};

/* Layout-verified wire POD <-> vendor SDK POD pairs */
// clang-format off
template <typename W, typename S> struct WirePodPair : std::false_type {};
template <> struct WirePodPair<faux_wire_guid, FMOD_GUID> : std::true_type {};
template <> struct WirePodPair<faux_wire_vec3, FMOD_VECTOR> : std::true_type {};
template <> struct WirePodPair<faux_wire_3d_attributes, FMOD_3D_ATTRIBUTES> : std::true_type {};
template <> struct WirePodPair<faux_wire_buffer_usage, FMOD_STUDIO_BUFFER_USAGE> : std::true_type {};
// clang-format on

template <typename T>
inline constexpr bool kIsWireOutScalar =
    std::is_same_v<T, int32_t> || std::is_same_v<T, uint32_t>;

template <typename T>
inline constexpr bool kIsSdkOutScalar = std::is_integral_v<T> || std::is_enum_v<T>;

/* Type-directed argument adapter between wire signature and vendor C function */
template <typename WireArg, typename SdkParam, typename Enable = void>
struct ArgAdapter;

/* 1. Out-pointer for 32-bit wire int/uint -> SDK int/uint/FMOD_BOOL/enum */
template <typename W, typename S>
struct ArgAdapter<
    W*, S*,
    std::enable_if_t<kIsWireOutScalar<W> && kIsSdkOutScalar<S> && !std::is_const_v<S>>> {
    W* dst;
    S tmp {};
    explicit ArgAdapter(W* p) : dst(p) {}
    S* get() { return dst ? &tmp : nullptr; }
    void commit(bool ok) const
    {
        if (ok && dst) *dst = static_cast<W>(tmp);
    }
};

/* 2. Exact match (handles, handle**, float*, char*, const char*, float, ...) */
template <typename T>
struct ArgAdapter<
    T, T,
    std::enable_if_t<
        !(std::is_pointer_v<T> && kIsWireOutScalar<std::remove_pointer_t<T>>)>> {
    T val;
    explicit ArgAdapter(T v) : val(v) {}
    T get() const { return val; }
    void commit(bool) const {}
};

/* 3. Scalar / enum value conversion (int32_t -> FMOD_BOOL/enum, uint32_t -> flags) */
template <typename W, typename S>
struct ArgAdapter<
    W, S,
    std::enable_if_t<
        !std::is_same_v<W, S> && !std::is_pointer_v<W> && !std::is_pointer_v<S> &&
        (std::is_arithmetic_v<W> || std::is_enum_v<W>) &&
        (std::is_arithmetic_v<S> || std::is_enum_v<S>)>> {
    S val;
    explicit ArgAdapter(W v) : val(static_cast<S>(v)) {}
    S get() const { return val; }
    void commit(bool) const {}
};

/* 4. Mutable wire POD* -> mutable SDK POD* */
template <typename W, typename S>
struct ArgAdapter<
    W*, S*,
    std::enable_if_t<
        WirePodPair<W, S>::value && !std::is_const_v<W> && !std::is_const_v<S>>> {
    S* ptr;
    explicit ArgAdapter(W* p) : ptr(reinterpret_cast<S*>(p)) {}
    S* get() const { return ptr; }
    void commit(bool) const {}
};

/* 5. Const wire POD* -> const or non-const SDK POD* (1.10 Set3DAttributes takes non-const) */
template <typename W, typename S>
struct ArgAdapter<
    const W*, S*, std::enable_if_t<WirePodPair<W, std::remove_const_t<S>>::value>> {
    S* ptr;
    explicit ArgAdapter(const W* p) : ptr(reinterpret_cast<S*>(const_cast<W*>(p))) {}
    S* get() const { return ptr; }
    void commit(bool) const {}
};

template <auto SdkFn, typename SdkRet, typename... SdkParams, typename... WArgs>
inline int32_t WireAdaptImpl(SdkRet (*)(SdkParams...), WArgs... args)
{
    static_assert(sizeof...(SdkParams) == sizeof...(WArgs), "Wire/SDK arity mismatch");
    std::tuple<ArgAdapter<WArgs, SdkParams>...> adapted(
        ArgAdapter<WArgs, SdkParams> { args }...
    );
    SdkRet r = std::apply([](auto&... a) { return SdkFn(a.get()...); }, adapted);
    if constexpr (std::is_same_v<SdkRet, FMOD_RESULT>) {
        bool ok = (r == FMOD_OK || r == FMOD_ERR_TRUNCATED);
        std::apply([ok](auto&... a) { (a.commit(ok), ...); }, adapted);
    }
    return static_cast<int32_t>(r);
}

template <auto SdkFn, typename... WArgs>
inline int32_t WireAdapt(WArgs... args)
{
    return WireAdaptImpl<SdkFn>(SdkFn, args...);
}

/* Typed userdata token adapters (wasm32 void* <-> uint32_t token) */
template <auto SetFn, typename Obj>
inline int32_t WireSetUserData(Obj* obj, uint32_t token)
{
    if (!obj) return FMOD_ERR_INVALID_HANDLE;
    return static_cast<int32_t>(
        SetFn(obj, reinterpret_cast<void*>(static_cast<uintptr_t>(token)))
    );
}

template <auto GetFn, typename Obj>
inline int32_t WireGetUserData(Obj* obj, uint32_t* out_token)
{
    if (!obj) return FMOD_ERR_INVALID_HANDLE;
    if (!out_token) return FMOD_ERR_INVALID_PARAM;
    void* val     = nullptr;
    FMOD_RESULT r = GetFn(obj, &val);
    if (r == FMOD_OK) {
        *out_token = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(val));
    }
    return static_cast<int32_t>(r);
}

/* Shared helpers for custom version-adapted ops */
FMOD_STUDIO_STOP_MODE SdkStopMode(int32_t wire_mode)
{
    return wire_mode == FAUX_WIRE_STOP_IMMEDIATE ? FMOD_STUDIO_STOP_IMMEDIATE
                                                 : FMOD_STUDIO_STOP_ALLOWFADEOUT;
}

void FillWireParamDesc(
    const FMOD_STUDIO_PARAMETER_DESCRIPTION* src, int32_t idx_hint,
    faux_wire_param_desc* dst
)
{
    memset(dst, 0, sizeof(*dst));
    dst->name_gptr    = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(src->name));
    dst->minimum      = src->minimum;
    dst->maximum      = src->maximum;
    dst->defaultvalue = src->defaultvalue;
    dst->type         = static_cast<int32_t>(src->type);
#if FMOD_VERSION >= 0x00020000
    dst->index    = idx_hint >= 0 ? idx_hint : 0;
    dst->id.data1 = src->id.data1;
    dst->id.data2 = src->id.data2;
    dst->flags    = static_cast<uint32_t>(src->flags);
    memcpy(&dst->guid, &src->guid, sizeof(dst->guid));
#else
    UNUSED(idx_hint);
    dst->index    = src->index;
    dst->id.data1 = static_cast<uint32_t>(src->index);
    dst->id.data2 = 0;
    dst->flags    = (src->type != FMOD_STUDIO_PARAMETER_GAME_CONTROLLED)
                      ? (FAUX_WIRE_PARAM_AUTOMATIC | FAUX_WIRE_PARAM_READONLY)
                      : 0u;
#endif
}

} // namespace

/* Declare all 201 extern "C" prototypes & WireOp_<name> traits from schema */
#define FAUX_WIRE_OP(name, sig)               \
    struct WireOp_##name : WireTrait<sig> {}; \
    extern "C" WireOp_##name::FnType faux_wire_##name;
#include "../include/fauxmod_wire_ops.def"
#undef FAUX_WIRE_OP

/* Thin extern "C" export binders (parameter types pulled from WireOp_<name>) */
#define WIRE_BIND_1(name, fn)                                                \
    extern "C" WireOp_##name::Ret faux_wire_##name(WireOp_##name::Arg<0> a0) \
    {                                                                        \
        return WireAdapt<fn>(a0);                                            \
    }
#define WIRE_BIND_2(name, fn)                              \
    extern "C" WireOp_##name::Ret faux_wire_##name(        \
        WireOp_##name::Arg<0> a0, WireOp_##name::Arg<1> a1 \
    )                                                      \
    {                                                      \
        return WireAdapt<fn>(a0, a1);                      \
    }
#define WIRE_BIND_3(name, fn)                                                        \
    extern "C" WireOp_##name::Ret faux_wire_##name(                                  \
        WireOp_##name::Arg<0> a0, WireOp_##name::Arg<1> a1, WireOp_##name::Arg<2> a2 \
    )                                                                                \
    {                                                                                \
        return WireAdapt<fn>(a0, a1, a2);                                            \
    }
#define WIRE_BIND_4(name, fn)                                                         \
    extern "C" WireOp_##name::Ret faux_wire_##name(                                   \
        WireOp_##name::Arg<0> a0, WireOp_##name::Arg<1> a1, WireOp_##name::Arg<2> a2, \
        WireOp_##name::Arg<3> a3                                                      \
    )                                                                                 \
    {                                                                                 \
        return WireAdapt<fn>(a0, a1, a2, a3);                                         \
    }
#define WIRE_BIND_5(name, fn)                                                         \
    extern "C" WireOp_##name::Ret faux_wire_##name(                                   \
        WireOp_##name::Arg<0> a0, WireOp_##name::Arg<1> a1, WireOp_##name::Arg<2> a2, \
        WireOp_##name::Arg<3> a3, WireOp_##name::Arg<4> a4                            \
    )                                                                                 \
    {                                                                                 \
        return WireAdapt<fn>(a0, a1, a2, a3, a4);                                     \
    }
#define WIRE_BIND_6(name, fn)                                                         \
    extern "C" WireOp_##name::Ret faux_wire_##name(                                   \
        WireOp_##name::Arg<0> a0, WireOp_##name::Arg<1> a1, WireOp_##name::Arg<2> a2, \
        WireOp_##name::Arg<3> a3, WireOp_##name::Arg<4> a4, WireOp_##name::Arg<5> a5  \
    )                                                                                 \
    {                                                                                 \
        return WireAdapt<fn>(a0, a1, a2, a3, a4, a5);                                 \
    }
#define WIRE_BIND_AS(name, fn, arity)                                \
    static_assert(WireOp_##name::kArity == (arity), #name " arity"); \
    WIRE_BIND_##arity(name, fn)
#define WIRE_BIND(name, arity) WIRE_BIND_AS(name, FMOD_##name, arity)

#define WIRE_BIND_USERDATA(prefix)                                           \
    extern "C" int32_t faux_wire_##prefix##_SetUserData(                     \
        WireOp_##prefix##_SetUserData::Arg<0> obj, uint32_t token            \
    )                                                                        \
    {                                                                        \
        return WireSetUserData<FMOD_##prefix##_SetUserData>(obj, token);     \
    }                                                                        \
    extern "C" int32_t faux_wire_##prefix##_GetUserData(                     \
        WireOp_##prefix##_GetUserData::Arg<0> obj, uint32_t* out_token       \
    )                                                                        \
    {                                                                        \
        return WireGetUserData<FMOD_##prefix##_GetUserData>(obj, out_token); \
    }

/* Typed userdata token storage bindings (7 classes -> 14 ops) */
WIRE_BIND_USERDATA(System)
WIRE_BIND_USERDATA(Channel)
WIRE_BIND_USERDATA(ChannelGroup)
WIRE_BIND_USERDATA(Studio_System)
WIRE_BIND_USERDATA(Studio_Bank)
WIRE_BIND_USERDATA(Studio_EventDescription)
WIRE_BIND_USERDATA(Studio_EventInstance)

/* ------------------------------------------------------------------ */
/* Direct type-adapted bindings (Name -> FMOD_<Name>)                 */
/* ------------------------------------------------------------------ */

// clang-format off
/* Core global & System */
WIRE_BIND(Memory_GetStats,              3)
WIRE_BIND(File_SetDiskBusy,             1)
WIRE_BIND(File_GetDiskBusy,             1)
WIRE_BIND(System_Release,               1)
WIRE_BIND(System_Close,                 1)
WIRE_BIND(System_Update,                1)
WIRE_BIND(System_GetNumDrivers,         2)
WIRE_BIND(System_SetDriver,             2)
WIRE_BIND(System_GetDriver,             2)
WIRE_BIND(System_SetSoftwareChannels,   2)
WIRE_BIND(System_GetSoftwareChannels,   2)
WIRE_BIND(System_SetSoftwareFormat,     4)
WIRE_BIND(System_GetSoftwareFormat,     4)
WIRE_BIND(System_SetDSPBufferSize,      3)
WIRE_BIND(System_GetDSPBufferSize,      3)
WIRE_BIND(System_Set3DSettings,         4)
WIRE_BIND(System_Get3DSettings,         4)
WIRE_BIND(System_MixerSuspend,          1)
WIRE_BIND(System_MixerResume,           1)
WIRE_BIND(System_LockDSP,               1)
WIRE_BIND(System_UnlockDSP,             1)
WIRE_BIND(System_GetChannelsPlaying,    3)
WIRE_BIND(System_CreateChannelGroup,    3)
WIRE_BIND(System_GetMasterChannelGroup, 2)
WIRE_BIND(System_GetMasterSoundGroup,   2)
WIRE_BIND(System_GetChannel,            3)
WIRE_BIND(System_PlaySound,             5)

/* Core ChannelGroup & Channel */
WIRE_BIND(ChannelGroup_Release,   1)
WIRE_BIND(ChannelGroup_Stop,      1)
WIRE_BIND(ChannelGroup_SetPaused, 2)
WIRE_BIND(ChannelGroup_GetPaused, 2)
WIRE_BIND(ChannelGroup_SetVolume, 2)
WIRE_BIND(ChannelGroup_GetVolume, 2)
WIRE_BIND(ChannelGroup_SetPitch,  2)
WIRE_BIND(ChannelGroup_GetPitch,  2)
WIRE_BIND(ChannelGroup_SetMute,     2)
WIRE_BIND(ChannelGroup_GetMute,     2)
WIRE_BIND(ChannelGroup_IsPlaying,   2)
WIRE_BIND(Channel_Stop,             1)
WIRE_BIND(Channel_SetPaused,        2)
WIRE_BIND(Channel_GetPaused,        2)
WIRE_BIND(Channel_SetVolume,        2)
WIRE_BIND(Channel_GetVolume,        2)
WIRE_BIND(Channel_SetPitch,         2)
WIRE_BIND(Channel_GetPitch,         2)
WIRE_BIND(Channel_SetMute,          2)
WIRE_BIND(Channel_GetMute,          2)
WIRE_BIND(Channel_IsPlaying,        2)

/* Studio System */
WIRE_BIND(Studio_ParseID,                   2)
WIRE_BIND(Studio_System_Release,            1)
WIRE_BIND(Studio_System_IsValid,            1)
WIRE_BIND(Studio_System_Update,             1)
WIRE_BIND(Studio_System_FlushCommands,      1)
WIRE_BIND(Studio_System_FlushSampleLoading, 1)
WIRE_BIND(Studio_System_UnloadAll,          1)
WIRE_BIND(Studio_System_GetEvent,           3)
WIRE_BIND(Studio_System_GetEventByID,       3)
WIRE_BIND(Studio_System_GetBus,             3)
WIRE_BIND(Studio_System_GetBusByID,         3)
WIRE_BIND(Studio_System_GetVCA,             3)
WIRE_BIND(Studio_System_GetVCAByID,         3)
WIRE_BIND(Studio_System_GetBank,            3)
WIRE_BIND(Studio_System_GetBankByID,        3)
WIRE_BIND(Studio_System_GetBankCount,       2)
WIRE_BIND(Studio_System_GetBankList,        4)
WIRE_BIND(Studio_System_LookupID,           3)
WIRE_BIND(Studio_System_LookupPath,         5)
WIRE_BIND(Studio_System_LoadBankFile,       4)
WIRE_BIND(Studio_System_GetNumListeners,    2)
WIRE_BIND(Studio_System_SetNumListeners,    2)
WIRE_BIND(Studio_System_GetListenerWeight,  3)
WIRE_BIND(Studio_System_SetListenerWeight,  3)
WIRE_BIND(Studio_System_GetBufferUsage,     2)
WIRE_BIND(Studio_System_ResetBufferUsage,   1)

/* Studio Bank */
WIRE_BIND(Studio_Bank_IsValid,               1)
WIRE_BIND(Studio_Bank_GetID,                 2)
WIRE_BIND(Studio_Bank_GetPath,               4)
WIRE_BIND(Studio_Bank_Unload,                1)
WIRE_BIND(Studio_Bank_LoadSampleData,        1)
WIRE_BIND(Studio_Bank_UnloadSampleData,      1)
WIRE_BIND(Studio_Bank_GetLoadingState,       2)
WIRE_BIND(Studio_Bank_GetSampleLoadingState, 2)
WIRE_BIND(Studio_Bank_GetStringCount,        2)
WIRE_BIND(Studio_Bank_GetStringInfo,         6)
WIRE_BIND(Studio_Bank_GetEventCount,         2)
WIRE_BIND(Studio_Bank_GetEventList,          4)
WIRE_BIND(Studio_Bank_GetBusCount,           2)
WIRE_BIND(Studio_Bank_GetBusList,            4)
WIRE_BIND(Studio_Bank_GetVCACount,           2)
WIRE_BIND(Studio_Bank_GetVCAList,            4)

/* Studio EventDescription */
WIRE_BIND(Studio_EventDescription_IsValid,               1)
WIRE_BIND(Studio_EventDescription_GetID,                 2)
WIRE_BIND(Studio_EventDescription_GetPath,               4)
WIRE_BIND(Studio_EventDescription_GetLength,             2)
WIRE_BIND(Studio_EventDescription_GetSoundSize,          2)
WIRE_BIND(Studio_EventDescription_IsSnapshot,            2)
WIRE_BIND(Studio_EventDescription_IsOneshot,             2)
WIRE_BIND(Studio_EventDescription_IsStream,              2)
WIRE_BIND(Studio_EventDescription_Is3D,                  2)
WIRE_BIND(Studio_EventDescription_CreateInstance,        2)
WIRE_BIND(Studio_EventDescription_GetInstanceCount,      2)
WIRE_BIND(Studio_EventDescription_GetInstanceList,       4)
WIRE_BIND(Studio_EventDescription_LoadSampleData,        1)
WIRE_BIND(Studio_EventDescription_UnloadSampleData,      1)
WIRE_BIND(Studio_EventDescription_GetSampleLoadingState, 2)
WIRE_BIND(Studio_EventDescription_ReleaseAllInstances,   1)

/* Studio EventInstance */
WIRE_BIND(Studio_EventInstance_IsValid,             1)
WIRE_BIND(Studio_EventInstance_GetDescription,      2)
WIRE_BIND(Studio_EventInstance_GetVolume,           3)
WIRE_BIND(Studio_EventInstance_SetVolume,           2)
WIRE_BIND(Studio_EventInstance_GetPitch,            3)
WIRE_BIND(Studio_EventInstance_SetPitch,            2)
WIRE_BIND(Studio_EventInstance_Get3DAttributes,     2)
WIRE_BIND(Studio_EventInstance_Set3DAttributes,     2)
WIRE_BIND(Studio_EventInstance_GetListenerMask,     2)
WIRE_BIND(Studio_EventInstance_SetListenerMask,     2)
WIRE_BIND(Studio_EventInstance_GetProperty,         3)
WIRE_BIND(Studio_EventInstance_SetProperty,         3)
WIRE_BIND(Studio_EventInstance_GetReverbLevel,      3)
WIRE_BIND(Studio_EventInstance_SetReverbLevel,      3)
WIRE_BIND(Studio_EventInstance_GetPaused,           2)
WIRE_BIND(Studio_EventInstance_SetPaused,           2)
WIRE_BIND(Studio_EventInstance_Start,               1)
WIRE_BIND(Studio_EventInstance_GetTimelinePosition, 2)
WIRE_BIND(Studio_EventInstance_SetTimelinePosition, 2)
WIRE_BIND(Studio_EventInstance_GetPlaybackState,    2)
WIRE_BIND(Studio_EventInstance_GetChannelGroup,     2)
WIRE_BIND(Studio_EventInstance_Release,             1)
WIRE_BIND(Studio_EventInstance_IsVirtual,           2)

/* Studio Bus & VCA */
WIRE_BIND(Studio_Bus_IsValid,            1)
WIRE_BIND(Studio_Bus_GetID,              2)
WIRE_BIND(Studio_Bus_GetPath,            4)
WIRE_BIND(Studio_Bus_GetVolume,          3)
WIRE_BIND(Studio_Bus_SetVolume,          2)
WIRE_BIND(Studio_Bus_GetPaused,          2)
WIRE_BIND(Studio_Bus_SetPaused,          2)
WIRE_BIND(Studio_Bus_GetMute,            2)
WIRE_BIND(Studio_Bus_SetMute,            2)
WIRE_BIND(Studio_Bus_LockChannelGroup,   1)
WIRE_BIND(Studio_Bus_UnlockChannelGroup, 1)
WIRE_BIND(Studio_Bus_GetChannelGroup,    2)
WIRE_BIND(Studio_VCA_IsValid,            1)
WIRE_BIND(Studio_VCA_GetID,              2)
WIRE_BIND(Studio_VCA_GetPath,            4)
WIRE_BIND(Studio_VCA_GetVolume,          3)
WIRE_BIND(Studio_VCA_SetVolume,          2)

/* Version-aliased single-name bindings */
#if FMOD_VERSION >= 0x00020000
WIRE_BIND(Studio_System_GetCoreSystem,                        2)
WIRE_BIND(Studio_EventDescription_GetParameterDescriptionCount, 2)
WIRE_BIND(Studio_EventDescription_HasSustainPoint,            2)
WIRE_BIND(Studio_EventInstance_KeyOff,                        1)
WIRE_BIND(Studio_EventInstance_GetParameterByName,            4)
WIRE_BIND(Studio_EventInstance_SetParameterByName,            4)
WIRE_BIND(Studio_EventInstance_SetParameterByNameWithLabel,   4)
WIRE_BIND(Studio_System_GetParameterByName,                   4)
WIRE_BIND(Studio_System_SetParameterByName,                   4)
#else
WIRE_BIND_AS(Studio_System_GetCoreSystem,                        FMOD_Studio_System_GetLowLevelSystem,           2)
WIRE_BIND_AS(Studio_EventDescription_GetParameterDescriptionCount, FMOD_Studio_EventDescription_GetParameterCount, 2)
WIRE_BIND_AS(Studio_EventDescription_HasSustainPoint,            FMOD_Studio_EventDescription_HasCue,            2)
WIRE_BIND_AS(Studio_EventInstance_KeyOff,                        FMOD_Studio_EventInstance_TriggerCue,           1)
WIRE_BIND_AS(Studio_EventInstance_GetParameterByName,            FMOD_Studio_EventInstance_GetParameterValue,    4)
#endif
// clang-format on

/* ------------------------------------------------------------------ */
/* Custom & cross-version adapted operations                          */
/* ------------------------------------------------------------------ */

extern "C" {

int32_t faux_wire_GetABIInfo(faux_wire_abi_info* out)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    out->magic        = FAUX_WIRE_MAGIC;
    out->wire_version = FAUX_WIRE_PROTOCOL_VERSION;
    out->sdk_version  = static_cast<uint32_t>(FMOD_VERSION);
#if defined(FAUXMOD_GUEST_THREADS)
    out->has_threads = 1u;
#else
    out->has_threads = 0u;
#endif
    return FMOD_OK;
}

int32_t faux_wire_Driver_Prepare(
    FMOD_SYSTEM* core, int32_t rate, int32_t channels, int32_t wire_fmt,
    uint32_t dsp_buf_len, int32_t dsp_num_bufs
)
{
    return static_cast<int32_t>(
        faux_guest_drv_prepare(core, rate, channels, wire_fmt, dsp_buf_len, dsp_num_bufs)
    );
}

int32_t faux_wire_Driver_Mix(uint8_t* dst_pcm, uint32_t frames)
{
    return static_cast<int32_t>(faux_guest_drv_mix(dst_pcm, frames));
}

int32_t faux_wire_Driver_StartThread(uint32_t max_frames)
{
    return faux_guest_drv_start_thread(max_frames);
}

void faux_wire_Driver_StopThread(void) { faux_guest_drv_stop_thread(); }

int32_t faux_wire_Debug_Initialize(uint32_t flags, int32_t mode, const char* filename)
{
    return static_cast<int32_t>(FMOD_Debug_Initialize(
        static_cast<FMOD_DEBUG_FLAGS>(flags), static_cast<FMOD_DEBUG_MODE>(mode), nullptr,
        filename
    ));
}

int32_t faux_wire_System_Create(FMOD_SYSTEM** out)
{
    return [](auto fn, FMOD_SYSTEM** p) -> int32_t {
        if constexpr (std::is_invocable_v<decltype(fn), FMOD_SYSTEM**, unsigned int>) {
            return static_cast<int32_t>(fn(p, FMOD_VERSION));
        } else {
            return static_cast<int32_t>(fn(p));
        }
    }(FMOD_System_Create, out);
}

int32_t faux_wire_System_Init(FMOD_SYSTEM* sys, int32_t maxchannels, uint32_t flags)
{
    flags &= ~0x00000002u; /* strip FMOD_INIT_MIX_FROM_UPDATE (removed in 2.04) */
#if !defined(FAUXMOD_GUEST_THREADS)
    flags |= FMOD_INIT_STREAM_FROM_UPDATE;
#endif
    return static_cast<int32_t>(
        FMOD_System_Init(sys, maxchannels, static_cast<FMOD_INITFLAGS>(flags), nullptr)
    );
}

int32_t faux_wire_System_GetVersion(FMOD_SYSTEM* sys, uint32_t* ver, uint32_t* build)
{
    unsigned int v = 0, b = 0;
    FMOD_RESULT r = [](auto fn, FMOD_SYSTEM* s, unsigned int* pv, unsigned int* pb) {
        if constexpr (std::is_invocable_v<
                          decltype(fn), FMOD_SYSTEM*, unsigned int*, unsigned int*>) {
            return fn(s, pv, pb);
        } else {
            return fn(s, pv);
        }
    }(FMOD_System_GetVersion, sys, &v, &b);
    if (r == FMOD_OK) {
        if (ver) *ver = v;
        if (build) *build = b;
    }
    return static_cast<int32_t>(r);
}

int32_t faux_wire_System_GetDriverInfo(
    FMOD_SYSTEM* sys, int32_t id, char* name, int32_t namelen, faux_wire_driver_info* out
)
{
    FMOD_GUID g {};
    int rate = 0, ch = 0;
    FMOD_SPEAKERMODE sm = FMOD_SPEAKERMODE_DEFAULT;
    FMOD_RESULT r =
        FMOD_System_GetDriverInfo(sys, id, name, namelen, &g, &rate, &sm, &ch);
    if (r == FMOD_OK && out) {
        memcpy(&out->guid, &g, sizeof(g));
        out->systemrate          = rate;
        out->speakermode         = static_cast<int32_t>(sm);
        out->speakermodechannels = ch;
        out->reserved            = 0;
    }
    return static_cast<int32_t>(r);
}

int32_t faux_wire_System_GetCPUUsage(FMOD_SYSTEM* sys, faux_wire_cpu_usage* out)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    memset(out, 0, sizeof(*out));
#if FMOD_VERSION >= 0x00020000
    FMOD_CPU_USAGE u {};
    FMOD_RESULT r = FMOD_System_GetCPUUsage(sys, &u);
    if (r == FMOD_OK) {
        out->dsp          = u.dsp;
        out->stream       = u.stream;
        out->geometry     = u.geometry;
        out->update       = u.update;
        out->convolution1 = u.convolution1;
        out->convolution2 = u.convolution2;
    }
    return static_cast<int32_t>(r);
#else
    float total = 0.0f;
    return static_cast<int32_t>(FMOD_System_GetCPUUsage(
        sys, &out->dsp, &out->stream, &out->geometry, &out->update, &total
    ));
#endif
}

int32_t faux_wire_Studio_System_Create(FMOD_STUDIO_SYSTEM** out)
{
    return static_cast<int32_t>(FMOD_Studio_System_Create(out, FMOD_VERSION));
}

int32_t faux_wire_Studio_System_Initialize(
    FMOD_STUDIO_SYSTEM* sys, int32_t maxchannels, uint32_t studioflags, uint32_t coreflags
)
{
    coreflags &= ~0x00000002u; /* strip FMOD_INIT_MIX_FROM_UPDATE (removed in 2.04) */
#if !defined(FAUXMOD_GUEST_THREADS)
    studioflags |=
        FMOD_STUDIO_INIT_SYNCHRONOUS_UPDATE | FMOD_STUDIO_INIT_LOAD_FROM_UPDATE;
    coreflags |= FMOD_INIT_STREAM_FROM_UPDATE;
#endif
    return static_cast<int32_t>(FMOD_Studio_System_Initialize(
        sys, maxchannels, static_cast<FMOD_STUDIO_INITFLAGS>(studioflags),
        static_cast<FMOD_INITFLAGS>(coreflags), nullptr
    ));
}

int32_t faux_wire_Studio_System_LoadBankMemory(
    FMOD_STUDIO_SYSTEM* sys, const char* buf, int32_t len, int32_t wire_mode,
    uint32_t flags, FMOD_STUDIO_BANK** out
)
{
    FMOD_STUDIO_LOAD_MEMORY_MODE m = (wire_mode == FAUX_WIRE_LOAD_MEMORY_POINT)
                                       ? FMOD_STUDIO_LOAD_MEMORY_POINT
                                       : FMOD_STUDIO_LOAD_MEMORY;
    return static_cast<int32_t>(FMOD_Studio_System_LoadBankMemory(
        sys, buf, len, m, static_cast<FMOD_STUDIO_LOAD_BANK_FLAGS>(flags), out
    ));
}

int32_t faux_wire_Studio_System_GetListenerAttributes(
    FMOD_STUDIO_SYSTEM* sys,
    int32_t idx,
    faux_wire_3d_attributes* attrs,
    faux_wire_vec3* atten
)
{
    return [](auto fn, FMOD_STUDIO_SYSTEM* s, int32_t i, faux_wire_3d_attributes* a,
              faux_wire_vec3* at) -> int32_t {
        if constexpr (std::is_invocable_v<
                          decltype(fn), FMOD_STUDIO_SYSTEM*, int, FMOD_3D_ATTRIBUTES*,
                          FMOD_VECTOR*>) {
            return static_cast<int32_t>(
                fn(s, i, reinterpret_cast<FMOD_3D_ATTRIBUTES*>(a),
                   reinterpret_cast<FMOD_VECTOR*>(at))
            );
        } else {
            if (at) memset(at, 0, sizeof(*at));
            return static_cast<int32_t>(
                fn(s, i, reinterpret_cast<FMOD_3D_ATTRIBUTES*>(a))
            );
        }
    }(FMOD_Studio_System_GetListenerAttributes, sys, idx, attrs, atten);
}

int32_t faux_wire_Studio_System_SetListenerAttributes(
    FMOD_STUDIO_SYSTEM* sys, int32_t idx, const faux_wire_3d_attributes* attrs,
    const faux_wire_vec3* atten
)
{
    return [](auto fn, FMOD_STUDIO_SYSTEM* s, int32_t i, const faux_wire_3d_attributes* a,
              const faux_wire_vec3* at) -> int32_t {
        if constexpr (std::is_invocable_v<
                          decltype(fn), FMOD_STUDIO_SYSTEM*, int,
                          const FMOD_3D_ATTRIBUTES*, const FMOD_VECTOR*>) {
            return static_cast<int32_t>(
                fn(s, i, reinterpret_cast<const FMOD_3D_ATTRIBUTES*>(a),
                   reinterpret_cast<const FMOD_VECTOR*>(at))
            );
        } else {
            UNUSED(at);
            return static_cast<int32_t>(
                fn(s, i,
                   const_cast<FMOD_3D_ATTRIBUTES*>(
                       reinterpret_cast<const FMOD_3D_ATTRIBUTES*>(a)
                   ))
            );
        }
    }(FMOD_Studio_System_SetListenerAttributes, sys, idx, attrs, atten);
}

int32_t
faux_wire_Studio_System_GetCPUUsage(FMOD_STUDIO_SYSTEM* sys, faux_wire_cpu_usage* out)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    memset(out, 0, sizeof(*out));
#if FMOD_VERSION >= 0x00020000
    FMOD_STUDIO_CPU_USAGE su {};
    FMOD_CPU_USAGE cu {};
    FMOD_RESULT r = FMOD_Studio_System_GetCPUUsage(sys, &su, &cu);
    if (r == FMOD_OK) {
        out->dsp          = cu.dsp;
        out->stream       = cu.stream;
        out->geometry     = cu.geometry;
        out->update       = cu.update;
        out->convolution1 = cu.convolution1;
        out->convolution2 = cu.convolution2;
        out->studio       = su.update;
    }
    return static_cast<int32_t>(r);
#else
    FMOD_STUDIO_CPU_USAGE u {};
    FMOD_RESULT r = FMOD_Studio_System_GetCPUUsage(sys, &u);
    if (r == FMOD_OK) {
        out->dsp      = u.dspusage;
        out->stream   = u.streamusage;
        out->geometry = u.geometryusage;
        out->update   = u.updateusage;
        out->studio   = u.studiousage;
    }
    return static_cast<int32_t>(r);
#endif
}

int32_t faux_wire_Studio_EventDescription_GetParameterDescriptionByIndex(
    FMOD_STUDIO_EVENTDESCRIPTION* d, int32_t idx, faux_wire_param_desc* out
)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    FMOD_STUDIO_PARAMETER_DESCRIPTION pd {};
#if FMOD_VERSION >= 0x00020000
    FMOD_RESULT r =
        FMOD_Studio_EventDescription_GetParameterDescriptionByIndex(d, idx, &pd);
#else
    FMOD_RESULT r = FMOD_Studio_EventDescription_GetParameterByIndex(d, idx, &pd);
#endif
    if (r == FMOD_OK) FillWireParamDesc(&pd, idx, out);
    return static_cast<int32_t>(r);
}

int32_t faux_wire_Studio_EventDescription_GetParameterDescriptionByName(
    FMOD_STUDIO_EVENTDESCRIPTION* d, const char* name, faux_wire_param_desc* out
)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    FMOD_STUDIO_PARAMETER_DESCRIPTION pd {};
#if FMOD_VERSION >= 0x00020000
    FMOD_RESULT r =
        FMOD_Studio_EventDescription_GetParameterDescriptionByName(d, name, &pd);
#else
    FMOD_RESULT r = FMOD_Studio_EventDescription_GetParameter(d, name, &pd);
#endif
    if (r == FMOD_OK) FillWireParamDesc(&pd, 0, out);
    return static_cast<int32_t>(r);
}

int32_t faux_wire_Studio_EventDescription_GetParameterDescriptionByID(
    FMOD_STUDIO_EVENTDESCRIPTION* d, uint32_t d1, uint32_t d2, faux_wire_param_desc* out
)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    FMOD_STUDIO_PARAMETER_DESCRIPTION pd {};
#if FMOD_VERSION >= 0x00020000
    FMOD_STUDIO_PARAMETER_ID id { d1, d2 };
    FMOD_RESULT r = FMOD_Studio_EventDescription_GetParameterDescriptionByID(d, id, &pd);
    if (r == FMOD_OK) FillWireParamDesc(&pd, 0, out);
#else
    UNUSED(d2);
    FMOD_RESULT r =
        FMOD_Studio_EventDescription_GetParameterByIndex(d, static_cast<int>(d1), &pd);
    if (r == FMOD_OK) FillWireParamDesc(&pd, static_cast<int32_t>(d1), out);
#endif
    return static_cast<int32_t>(r);
}

int32_t faux_wire_Studio_EventDescription_GetMinMaxDistance(
    FMOD_STUDIO_EVENTDESCRIPTION* d, float* min_out, float* max_out
)
{
    float mn = 0.0f, mx = 0.0f;
    FMOD_RESULT r;
#if FMOD_VERSION >= 0x00020000
    r = [](auto fn, FMOD_STUDIO_EVENTDESCRIPTION* ed, float* pmin, float* pmax) {
        if constexpr (std::is_invocable_v<
                          decltype(fn), FMOD_STUDIO_EVENTDESCRIPTION*, float*, float*,
                          FMOD_BOOL>) {
            return fn(ed, pmin, pmax, true);
        } else {
            return fn(ed, pmin, pmax);
        }
    }(FMOD_Studio_EventDescription_GetMinMaxDistance, d, &mn, &mx);
#else
    r = FMOD_Studio_EventDescription_GetMinimumDistance(d, &mn);
    if (r == FMOD_OK) r = FMOD_Studio_EventDescription_GetMaximumDistance(d, &mx);
#endif
    if (r == FMOD_OK) {
        if (min_out) *min_out = mn;
        if (max_out) *max_out = mx;
    }
    return static_cast<int32_t>(r);
}

int32_t
faux_wire_Studio_EventInstance_Stop(FMOD_STUDIO_EVENTINSTANCE* i, int32_t wire_mode)
{
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_Stop(i, SdkStopMode(wire_mode))
    );
}

int32_t faux_wire_Studio_Bus_StopAllEvents(FMOD_STUDIO_BUS* b, int32_t wire_mode)
{
    return static_cast<int32_t>(FMOD_Studio_Bus_StopAllEvents(b, SdkStopMode(wire_mode)));
}

int32_t faux_wire_Studio_EventInstance_GetParameterByID(
    FMOD_STUDIO_EVENTINSTANCE* i, uint32_t d1, uint32_t d2, float* val, float* finalval
)
{
#if FMOD_VERSION >= 0x00020000
    FMOD_STUDIO_PARAMETER_ID id { d1, d2 };
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_GetParameterByID(i, id, val, finalval)
    );
#else
    UNUSED(d2);
    return static_cast<int32_t>(FMOD_Studio_EventInstance_GetParameterValueByIndex(
        i, static_cast<int>(d1), val, finalval
    ));
#endif
}

int32_t faux_wire_Studio_EventInstance_SetParameterByID(
    FMOD_STUDIO_EVENTINSTANCE* i, uint32_t d1, uint32_t d2, float val, int32_t ignoreseek
)
{
#if FMOD_VERSION >= 0x00020000
    FMOD_STUDIO_PARAMETER_ID id { d1, d2 };
    return static_cast<int32_t>(FMOD_Studio_EventInstance_SetParameterByID(
        i, id, val, static_cast<FMOD_BOOL>(ignoreseek)
    ));
#else
    UNUSED(d2, ignoreseek);
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_SetParameterValueByIndex(i, static_cast<int>(d1), val)
    );
#endif
}

int32_t faux_wire_Studio_EventInstance_GetParameterValueByIndex(
    FMOD_STUDIO_EVENTINSTANCE* i, int32_t idx, float* val, float* finalval
)
{
#if FMOD_VERSION >= 0x00020000
    FMOD_STUDIO_EVENTDESCRIPTION* desc = nullptr;
    FMOD_STUDIO_PARAMETER_DESCRIPTION pd {};
    FMOD_RESULT r = FMOD_Studio_EventInstance_GetDescription(i, &desc);
    if (r != FMOD_OK || !desc) return static_cast<int32_t>(r);
    r = FMOD_Studio_EventDescription_GetParameterDescriptionByIndex(desc, idx, &pd);
    if (r != FMOD_OK) return static_cast<int32_t>(r);
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_GetParameterByID(i, pd.id, val, finalval)
    );
#else
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_GetParameterValueByIndex(i, idx, val, finalval)
    );
#endif
}

int32_t faux_wire_Studio_EventInstance_SetParameterValueByIndex(
    FMOD_STUDIO_EVENTINSTANCE* i, int32_t idx, float val
)
{
#if FMOD_VERSION >= 0x00020000
    FMOD_STUDIO_EVENTDESCRIPTION* desc = nullptr;
    FMOD_STUDIO_PARAMETER_DESCRIPTION pd {};
    FMOD_RESULT r = FMOD_Studio_EventInstance_GetDescription(i, &desc);
    if (r != FMOD_OK || !desc) return static_cast<int32_t>(r);
    r = FMOD_Studio_EventDescription_GetParameterDescriptionByIndex(desc, idx, &pd);
    if (r != FMOD_OK) return static_cast<int32_t>(r);
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_SetParameterByID(i, pd.id, val, 0)
    );
#else
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_SetParameterValueByIndex(i, idx, val)
    );
#endif
}

#if FMOD_VERSION >= 0x00020000
int32_t faux_wire_Studio_System_GetParameterByID(
    FMOD_STUDIO_SYSTEM* sys, uint32_t d1, uint32_t d2, float* val, float* finalval
)
{
    FMOD_STUDIO_PARAMETER_ID id { d1, d2 };
    return static_cast<int32_t>(
        FMOD_Studio_System_GetParameterByID(sys, id, val, finalval)
    );
}

int32_t faux_wire_Studio_System_SetParameterByID(
    FMOD_STUDIO_SYSTEM* sys, uint32_t d1, uint32_t d2, float val, int32_t ignoreseek
)
{
    FMOD_STUDIO_PARAMETER_ID id { d1, d2 };
    return static_cast<int32_t>(FMOD_Studio_System_SetParameterByID(
        sys, id, val, static_cast<FMOD_BOOL>(ignoreseek)
    ));
}

int32_t faux_wire_Studio_System_GetParameterDescriptionByName(
    FMOD_STUDIO_SYSTEM* sys, const char* name, faux_wire_param_desc* out
)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    FMOD_STUDIO_PARAMETER_DESCRIPTION d {};
    FMOD_RESULT r = FMOD_Studio_System_GetParameterDescriptionByName(sys, name, &d);
    if (r == FMOD_OK) FillWireParamDesc(&d, 0, out);
    return static_cast<int32_t>(r);
}

int32_t faux_wire_Studio_System_GetParameterDescriptionByID(
    FMOD_STUDIO_SYSTEM* sys, uint32_t d1, uint32_t d2, faux_wire_param_desc* out
)
{
    if (!out) return FMOD_ERR_INVALID_PARAM;
    FMOD_STUDIO_PARAMETER_ID id { d1, d2 };
    FMOD_STUDIO_PARAMETER_DESCRIPTION d {};
    FMOD_RESULT r = FMOD_Studio_System_GetParameterDescriptionByID(sys, id, &d);
    if (r == FMOD_OK) FillWireParamDesc(&d, 0, out);
    return static_cast<int32_t>(r);
}

int32_t faux_wire_Studio_EventInstance_SetParameterByIDWithLabel(
    FMOD_STUDIO_EVENTINSTANCE* i, uint32_t d1, uint32_t d2, const char* label,
    int32_t ignoreseek
)
{
    FMOD_STUDIO_PARAMETER_ID id { d1, d2 };
    return static_cast<int32_t>(FMOD_Studio_EventInstance_SetParameterByIDWithLabel(
        i, id, label, static_cast<FMOD_BOOL>(ignoreseek)
    ));
}
#else
int32_t faux_wire_Studio_System_GetParameterByName(
    FMOD_STUDIO_SYSTEM*, const char*, float*, float*
)
{
    return FMOD_ERR_UNSUPPORTED;
}
int32_t faux_wire_Studio_System_SetParameterByName(
    FMOD_STUDIO_SYSTEM*, const char*, float, int32_t
)
{
    return FMOD_ERR_UNSUPPORTED;
}
int32_t faux_wire_Studio_System_GetParameterByID(
    FMOD_STUDIO_SYSTEM*, uint32_t, uint32_t, float*, float*
)
{
    return FMOD_ERR_UNSUPPORTED;
}
int32_t faux_wire_Studio_System_SetParameterByID(
    FMOD_STUDIO_SYSTEM*, uint32_t, uint32_t, float, int32_t
)
{
    return FMOD_ERR_UNSUPPORTED;
}
int32_t faux_wire_Studio_System_GetParameterDescriptionByName(
    FMOD_STUDIO_SYSTEM*, const char*, faux_wire_param_desc*
)
{
    return FMOD_ERR_UNSUPPORTED;
}
int32_t faux_wire_Studio_System_GetParameterDescriptionByID(
    FMOD_STUDIO_SYSTEM*, uint32_t, uint32_t, faux_wire_param_desc*
)
{
    return FMOD_ERR_UNSUPPORTED;
}
int32_t faux_wire_Studio_EventInstance_SetParameterByName(
    FMOD_STUDIO_EVENTINSTANCE* i, const char* name, float val, int32_t ignoreseek
)
{
    UNUSED(ignoreseek);
    return static_cast<int32_t>(
        FMOD_Studio_EventInstance_SetParameterValue(i, name, val)
    );
}
int32_t faux_wire_Studio_EventInstance_SetParameterByNameWithLabel(
    FMOD_STUDIO_EVENTINSTANCE*, const char*, const char*, int32_t
)
{
    return FMOD_ERR_UNSUPPORTED;
}
int32_t faux_wire_Studio_EventInstance_SetParameterByIDWithLabel(
    FMOD_STUDIO_EVENTINSTANCE*, uint32_t, uint32_t, const char*, int32_t
)
{
    return FMOD_ERR_UNSUPPORTED;
}
#endif

} // extern "C"
