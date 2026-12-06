/* abi_studio.cpp - Compile-time FMOD Studio C and C++ FMOD::Studio::* frontend.
 *
 * Compiled directly against the official vendor <fmod_studio.h> and
 * <fmod_studio.hpp> headers extracted from FAUXMOD_FMOD_SDK (1.10 or 2.x).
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
#include <fmod_studio.h>
#include <fmod_studio.hpp>

#include "../core/core_internal.hpp"
#include "cpp_forward.hpp"

#include <algorithm>
#include <stdlib.h>
#include <string.h>

using namespace faux;

static_assert(sizeof(FMOD_STUDIO_BUFFER_USAGE) == sizeof(faux_wire_buffer_usage),
              "FMOD_STUDIO_BUFFER_USAGE size");

namespace {

int32_t ToWireStopMode(FMOD_STUDIO_STOP_MODE mode) {
    return mode == FMOD_STUDIO_STOP_IMMEDIATE ? FAUX_WIRE_STOP_IMMEDIATE
                                              : FAUX_WIRE_STOP_ALLOWFADEOUT;
}

void FillHostParamDesc(const faux_wire_param_desc &w,
                       FMOD_STUDIO_PARAMETER_DESCRIPTION *dst) {
    if (!dst) return;
    *dst = {};
    dst->name = InternGuestString(w.name_gptr);
    dst->minimum = w.minimum;
    dst->maximum = w.maximum;
    dst->defaultvalue = w.defaultvalue;
    dst->type = static_cast<FMOD_STUDIO_PARAMETER_TYPE>(w.type);
#if FMOD_VERSION >= 0x00020000
    dst->id.data1 = w.id.data1;
    dst->id.data2 = w.id.data2;
    dst->flags = static_cast<FMOD_STUDIO_PARAMETER_FLAGS>(w.flags);
    memcpy(&dst->guid, &w.guid, sizeof(dst->guid));
#else
    dst->index = w.index;
#endif
}

template <typename Obj, typename WireOp>
FMOD_BOOL StudioIsValid(WireOp wire_op, Obj *obj) {
    auto h = RequireHandle(obj);
    if (!h) return 0;

    ApiScope scope;
    return wire_op(h);
}

template <typename Obj, typename WireOp>
FMOD_RESULT StudioCall0(WireOp wire_op, Obj *obj) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire_op(h));
}

template <typename WireT, typename Obj, typename ValT, typename WireOp>
FMOD_RESULT StudioSet1(WireOp wire_op, Obj *obj, ValT val) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire_op(h, static_cast<WireT>(val)));
}

template <typename WireT, typename Obj, typename OutT, typename WireOp>
FMOD_RESULT StudioGet1(WireOp wire_op, Obj *obj, OutT *out) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<WireT>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire_op(h, p_v);
    if (r == FMOD_OK && out) *out = static_cast<OutT>(ReadVal(p_v));
    return static_cast<FMOD_RESULT>(r);
}

template <typename WireT, typename Obj, typename OutT, typename WireOp>
FMOD_RESULT StudioGet2(WireOp wire_op, Obj *obj, OutT *a, OutT *b) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_a = scope.alloc<WireT>();
    auto p_b = scope.alloc<WireT>();
    if (!p_a || !p_b) return FMOD_ERR_MEMORY;

    int32_t r = wire_op(h, p_a, p_b);
    if (r == FMOD_OK) {
        if (a) *a = static_cast<OutT>(ReadVal(p_a));
        if (b) *b = static_cast<OutT>(ReadVal(p_b));
    }
    return static_cast<FMOD_RESULT>(r);
}

template <typename WireT, typename Obj, typename IdxT, typename OutT, typename WireOp>
FMOD_RESULT StudioGetIndexed1(WireOp wire_op, Obj *obj, IdxT idx, OutT *out) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v = scope.alloc<WireT>();
    if (!p_v) return FMOD_ERR_MEMORY;

    int32_t r = wire_op(h, static_cast<int32_t>(idx), p_v);
    if (r == FMOD_OK && out) *out = static_cast<OutT>(ReadVal(p_v));
    return static_cast<FMOD_RESULT>(r);
}

template <typename WireT, typename Obj, typename IdxT, typename ValT, typename WireOp>
FMOD_RESULT StudioSetIndexed1(WireOp wire_op, Obj *obj, IdxT idx, ValT val) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire_op(h, static_cast<int32_t>(idx), static_cast<WireT>(val)));
}

template <typename Obj, typename WireOp>
FMOD_RESULT StudioGetID(WireOp wire_op, Obj *obj, FMOD_GUID *id) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!id) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_id = scope.alloc<faux_wire_guid>();
    if (!p_id) return FMOD_ERR_MEMORY;

    int32_t r = wire_op(h, p_id);
    if (r == FMOD_OK) {
        faux_wire_guid wg = ReadVal(p_id);
        memcpy(id, &wg, sizeof(*id));
    }
    return static_cast<FMOD_RESULT>(r);
}

template <typename Obj, typename WireOp>
FMOD_RESULT StudioGetPath(WireOp wire_op, Obj *obj, char *path, int size,
                          int *retrieved) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (size < 0 || (!path && size > 0))
        return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    GuestPtr<char> g_buf(0);
    int32_t wire_size = 0;
    if (path && size > 0) {
        g_buf = scope.alloc<char>(static_cast<size_t>(size) + 1u);
        if (!g_buf) return FMOD_ERR_MEMORY;
        wire_size = static_cast<int32_t>(size);
    }
    GuestPtr<int32_t> p_ret(0);
    if (retrieved) {
        p_ret = scope.alloc<int32_t>();
        if (!p_ret) return FMOD_ERR_MEMORY;
    }

    int32_t r = wire_op(h, g_buf, wire_size, p_ret);
    if (r == FMOD_OK || r == FMOD_ERR_TRUNCATED) {
        if (path && size > 0) ReadCStr(g_buf, path, static_cast<size_t>(size));
        if (retrieved) *retrieved = ReadVal(p_ret);
    }
    return static_cast<FMOD_RESULT>(r);
}

template <typename OutObj, typename Obj, typename WireOp>
FMOD_RESULT StudioGetHandle(WireOp wire_op, Obj *obj, OutObj **out) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!out) return FMOD_ERR_INVALID_PARAM;
    *out = nullptr;

    ApiScope scope;
    auto p_out = scope.alloc<GuestHandle<OutObj>>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire_op(h, p_out);
    if (r == FMOD_OK) {
        *out = ReadVal(p_out).to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

template <typename Obj>
FMOD_RESULT StudioGetUserData(Obj *obj, void **userdata) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectGetUserData(h, userdata);
}

template <typename Obj>
FMOD_RESULT StudioSetUserData(Obj *obj, void *userdata) {
    auto h = RequireHandle(obj);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    return ObjectSetUserData(h, userdata);
}

template <typename OwnerTag, typename ObjType, typename WireOp>
FMOD_RESULT FetchHandleList(WireOp wire_op, OwnerTag *owner_host,
                            ObjType **array, int capacity, int *count) {
    auto owner = RequireHandle(owner_host);
    if (!owner) return FMOD_ERR_INVALID_HANDLE;
    if (capacity < 0 || (capacity > 0 && !array)) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    size_t nslots = capacity > 0 ? static_cast<size_t>(capacity) : 1u;
    auto p_arr   = scope.alloc<GuestHandle<ObjType>>(nslots);
    auto p_count = scope.alloc<int32_t>();
    if (!p_arr || !p_count) return FMOD_ERR_MEMORY;
    auto arg_arr = capacity > 0 ? p_arr : GuestPtr<GuestHandle<ObjType>>(0);
    int32_t r = wire_op(owner, arg_arr, static_cast<int32_t>(capacity), p_count);
    if (r == FMOD_OK) {
        int32_t got = ReadVal(p_count);
        if (count) *count = got;
        if (array && capacity > 0) {
            int32_t lim = std::min(got, static_cast<int32_t>(capacity));
            for (int32_t i = 0; i < lim; i++) {
                array[i] = ReadVal(p_arr.at(static_cast<size_t>(i))).to_host();
            }
        }
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT LoadBankPointTracked(GuestHandle<FMOD_STUDIO_SYSTEM> sys_h,
                                 const void *host_bytes, uint32_t length,
                                 uint32_t flags, FMOD_STUDIO_BANK **out_bank) {
    if (!host_bytes || length == 0) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    /* FMOD_STUDIO_LOAD_MEMORY_POINT requires 32-byte alignment */
    GuestPtr<uint8_t> raw_gbuf = GuestHeapAlloc(length + 32u);
    if (!raw_gbuf) return FMOD_ERR_MEMORY;
    GuestPtr<uint8_t> aligned_gbuf = raw_gbuf.aligned_up(32u);
    if (!CopyIn(aligned_gbuf, static_cast<const uint8_t *>(host_bytes), length)) {
        GuestHeapFree(raw_gbuf);
        return FMOD_ERR_MEMORY;
    }

    auto p_bank = scope.alloc<GuestHandle<FMOD_STUDIO_BANK>>();
    if (!p_bank) {
        GuestHeapFree(raw_gbuf);
        return FMOD_ERR_MEMORY;
    }
    int32_t r = wire::Studio_System_LoadBankMemory(
        sys_h, aligned_gbuf.as_bytes<const char>(), static_cast<int32_t>(length),
        static_cast<int32_t>(FAUX_WIRE_LOAD_MEMORY_POINT), flags, p_bank);
    if (r != FMOD_OK) {
        GuestHeapFree(raw_gbuf);
        return static_cast<FMOD_RESULT>(r);
    }
    GuestHandle<FMOD_STUDIO_BANK> bank_h = ReadVal(p_bank);
    TrackBankMemory(bank_h, raw_gbuf);
    if (out_bank) *out_bank = bank_h.to_host();
    return FMOD_OK;
}

template <typename OutObj, typename WireOp>
FMOD_RESULT StudioLookupByPath(WireOp wire_op,
                               FMOD_STUDIO_SYSTEM *system,
                               const char *path, OutObj **out) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!path) return FMOD_ERR_INVALID_PARAM;
    if (out) *out = nullptr;

    ApiScope scope;
    auto g_path = scope.dup_str(path);
    auto p_out  = scope.alloc<GuestHandle<OutObj>>();
    if (!g_path || !p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire_op(h, g_path, p_out);
    if (r == FMOD_OK && out) *out = ReadVal(p_out).to_host();
    return static_cast<FMOD_RESULT>(r);
}

template <typename OutObj, typename WireOp>
FMOD_RESULT StudioLookupByID(WireOp wire_op,
                             FMOD_STUDIO_SYSTEM *system,
                             const FMOD_GUID *id, OutObj **out,
                             bool reject_zero_guid = false) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!id) return FMOD_ERR_INVALID_PARAM;
    if (out) *out = nullptr;
    if (reject_zero_guid && id->Data1 == 0 && id->Data2 == 0 && id->Data3 == 0)
        return FMOD_ERR_EVENT_NOTFOUND;

    ApiScope scope;
    faux_wire_guid wg{};
    memcpy(&wg, id, sizeof(wg));

    auto p_id  = scope.in_pod(wg);
    auto p_out = scope.alloc<GuestHandle<OutObj>>();
    if (!p_id || !p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire_op(h, p_id, p_out);
    if (r == FMOD_OK && out) *out = ReadVal(p_out).to_host();
    return static_cast<FMOD_RESULT>(r);
}

bool ParseHostGuid(const char *s, FMOD_GUID *out) {
    auto hex_nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    auto hex_u32 = [&](const char *p, int n, uint32_t &v) -> bool {
        v = 0;
        for (int i = 0; i < n; i++) {
            int nib = hex_nib(p[i]);
            if (nib < 0) return false;
            v = (v << 4) | static_cast<uint32_t>(nib);
        }
        return true;
    };

    if (!s || s[0] != '{' || strlen(s) != 38 || s[37] != '}') return false;
    if (s[9] != '-' || s[14] != '-' || s[19] != '-' || s[24] != '-') return false;

    uint32_t d1 = 0, d2 = 0, d3 = 0, b = 0;
    if (!hex_u32(s + 1, 8, d1) || !hex_u32(s + 10, 4, d2) || !hex_u32(s + 15, 4, d3))
        return false;

    FMOD_GUID g{};
    g.Data1 = d1;
    g.Data2 = static_cast<unsigned short>(d2);
    g.Data3 = static_cast<unsigned short>(d3);

    for (int i = 0; i < 2; i++) {
        if (!hex_u32(s + 20 + i * 2, 2, b)) return false;
        g.Data4[i] = static_cast<unsigned char>(b);
    }
    for (int i = 0; i < 6; i++) {
        if (!hex_u32(s + 25 + i * 2, 2, b)) return false;
        g.Data4[2 + i] = static_cast<unsigned char>(b);
    }
    *out = g;
    return true;
}

} // namespace

extern "C" {

/* ------------------------------------------------------------------ */
/* Studio Global & System                                             */
/* ------------------------------------------------------------------ */

FMOD_RESULT F_API FMOD_Studio_ParseID(const char *idstring, FMOD_GUID *id) {
    if (!idstring || !id) return FMOD_ERR_INVALID_PARAM;
    return ParseHostGuid(idstring, id) ? FMOD_OK : FMOD_ERR_INVALID_PARAM;
}

#if FMOD_VERSION >= 0x00020400
FMOD_RESULT F_API FMOD_Studio_HashAudioTableKey(const char *key,
                                                unsigned long long *hash) {
    UNUSED(key, hash);
    return Reject("FMOD_Studio_HashAudioTableKey", "programmer audio table key");
}
#endif

FMOD_RESULT F_API FMOD_Studio_System_Create(FMOD_STUDIO_SYSTEM **system,
                                            unsigned int headerversion) {
    UNUSED(headerversion);
    if (!system) return FMOD_ERR_INVALID_PARAM;
    *system = nullptr;
    if (EnsureAutoStarted() != 0) return FMOD_ERR_INITIALIZATION;

    ApiScope scope;
    auto p_out = scope.alloc<GuestHandle<FMOD_STUDIO_SYSTEM>>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_Create(p_out);
    if (r == FMOD_OK) {
        GuestHandle<FMOD_STUDIO_SYSTEM> out_h = ReadVal(p_out);
        RecordStudioSystem(out_h);
        *system = out_h.to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_Release(FMOD_STUDIO_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    DeactivateSystemAudio();
    ReclaimObjectUserData(h);

    int32_t r;
    {
        ApiScope scope;
        r = wire::Studio_System_Release(h);
        ReleaseDspLockHold();
    }
    ReleaseAllBankMemory();
    RecordStudioSystem(GuestHandle<FMOD_STUDIO_SYSTEM>{});
    RecordCoreSystem(GuestHandle<FMOD_SYSTEM>{});
    return static_cast<FMOD_RESULT>(r);
}

FMOD_BOOL F_API FMOD_Studio_System_IsValid(FMOD_STUDIO_SYSTEM *system) {
    return StudioIsValid(wire::Studio_System_IsValid, system);
}

static FMOD_RESULT StudioGetCoreInternal(FMOD_STUDIO_SYSTEM *system,
                                         FMOD_SYSTEM **out_core) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!out_core) return FMOD_ERR_INVALID_PARAM;
    *out_core = nullptr;

    ApiScope scope;
    auto p_core = scope.alloc<GuestHandle<FMOD_SYSTEM>>();
    if (!p_core) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetCoreSystem(h, p_core);
    if (r == FMOD_OK) {
        GuestHandle<FMOD_SYSTEM> core_h = ReadVal(p_core);
        RecordCoreSystem(core_h);
        *out_core = core_h.to_host();
    }
    return static_cast<FMOD_RESULT>(r);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_System_GetCoreSystem(FMOD_STUDIO_SYSTEM *system,
                                                   FMOD_SYSTEM **coresystem) {
    return StudioGetCoreInternal(system, coresystem);
}
#else
FMOD_RESULT F_API FMOD_Studio_System_GetLowLevelSystem(
    FMOD_STUDIO_SYSTEM *system, FMOD_SYSTEM **lowlevelsystem) {
    return StudioGetCoreInternal(system, lowlevelsystem);
}
#endif

FMOD_RESULT F_API FMOD_Studio_System_Initialize(
    FMOD_STUDIO_SYSTEM *system, int maxchannels,
    FMOD_STUDIO_INITFLAGS studioflags, FMOD_INITFLAGS flags,
    void *extradriverdata) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (extradriverdata) {
        Log(kLogInfo, "Studio_Initialize: extradriverdata %p not forwarded",
            extradriverdata);
    }

    GuestHandle<FMOD_SYSTEM> core = CurrentCoreSystem();
    if (!core) {
        FMOD_SYSTEM *cs = nullptr;
        FMOD_RESULT cr = StudioGetCoreInternal(system, &cs);
        if (cr != FMOD_OK || !cs) return FMOD_ERR_INITIALIZATION;
        core = CurrentCoreSystem();
    }

    FMOD_RESULT pr = PrepareGuestDriver(core);
    if (pr != FMOD_OK) return pr;

    int32_t r;
    {
        ApiScope scope;
        r = wire::Studio_System_Initialize(h, static_cast<int32_t>(maxchannels),
                              static_cast<uint32_t>(studioflags),
                              static_cast<uint32_t>(flags));
    }
    if (r == FMOD_OK) {
        ActivateSystemAudio(core);
    } else {
        AudioCloseSink();
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_Update(FMOD_STUDIO_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    /* Defer frame update while background bank loader owns g_api_lock */
    if (!TryAcquireApiLock()) return FMOD_OK;
    uint32_t saved = ScratchGetCursor();
    int32_t r = wire::Studio_System_Update(h);
    ScratchSetCursor(saved);
    ReleaseApiLock();
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_FlushCommands(FMOD_STUDIO_SYSTEM *system) {
    return StudioCall0(wire::Studio_System_FlushCommands, system);
}

FMOD_RESULT F_API FMOD_Studio_System_FlushSampleLoading(
    FMOD_STUDIO_SYSTEM *system) {
    return StudioCall0(wire::Studio_System_FlushSampleLoading, system);
}

FMOD_RESULT F_API FMOD_Studio_System_UnloadAll(FMOD_STUDIO_SYSTEM *system) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    int32_t r;
    {
        ApiScope scope;
        r = wire::Studio_System_UnloadAll(h);
        if (HasAnyBankMemory()) {
            /* UnloadAll is queued asynchronously (and deferred in
             * SYNCHRONOUS_UPDATE); flush before freeing LOAD_MEMORY_POINT
             * buffers so guest threads never read freed heap memory. */
            wire::Studio_System_FlushCommands(h);
            ReleaseAllBankMemory();
        }
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_GetEvent(
    FMOD_STUDIO_SYSTEM *system, const char *pathOrID,
    FMOD_STUDIO_EVENTDESCRIPTION **event) {
    return StudioLookupByPath(wire::Studio_System_GetEvent, system, pathOrID, event);
}

FMOD_RESULT F_API FMOD_Studio_System_GetEventByID(
    FMOD_STUDIO_SYSTEM *system, const FMOD_GUID *id,
    FMOD_STUDIO_EVENTDESCRIPTION **event) {
    return StudioLookupByID(wire::Studio_System_GetEventByID, system, id,
                            event, true);
}

FMOD_RESULT F_API FMOD_Studio_System_GetBus(FMOD_STUDIO_SYSTEM *system,
                                            const char *pathOrID,
                                            FMOD_STUDIO_BUS **bus) {
    return StudioLookupByPath(wire::Studio_System_GetBus, system, pathOrID, bus);
}

FMOD_RESULT F_API FMOD_Studio_System_GetBusByID(FMOD_STUDIO_SYSTEM *system,
                                                const FMOD_GUID *id,
                                                FMOD_STUDIO_BUS **bus) {
    return StudioLookupByID(wire::Studio_System_GetBusByID, system, id, bus);
}

FMOD_RESULT F_API FMOD_Studio_System_GetVCA(FMOD_STUDIO_SYSTEM *system,
                                            const char *pathOrID,
                                            FMOD_STUDIO_VCA **vca) {
    return StudioLookupByPath(wire::Studio_System_GetVCA, system, pathOrID, vca);
}

FMOD_RESULT F_API FMOD_Studio_System_GetVCAByID(FMOD_STUDIO_SYSTEM *system,
                                                const FMOD_GUID *id,
                                                FMOD_STUDIO_VCA **vca) {
    return StudioLookupByID(wire::Studio_System_GetVCAByID, system, id, vca);
}

FMOD_RESULT F_API FMOD_Studio_System_GetBank(FMOD_STUDIO_SYSTEM *system,
                                             const char *pathOrID,
                                             FMOD_STUDIO_BANK **bank) {
    return StudioLookupByPath(wire::Studio_System_GetBank, system, pathOrID, bank);
}

FMOD_RESULT F_API FMOD_Studio_System_GetBankByID(FMOD_STUDIO_SYSTEM *system,
                                                 const FMOD_GUID *id,
                                                 FMOD_STUDIO_BANK **bank) {
    return StudioLookupByID(wire::Studio_System_GetBankByID, system, id, bank);
}

FMOD_RESULT F_API FMOD_Studio_System_GetBankCount(FMOD_STUDIO_SYSTEM *system,
                                                  int *count) {
    return StudioGet1<int32_t>(wire::Studio_System_GetBankCount, system, count);
}

FMOD_RESULT F_API FMOD_Studio_System_GetBankList(FMOD_STUDIO_SYSTEM *system,
                                                 FMOD_STUDIO_BANK **array,
                                                 int capacity, int *count) {
    return FetchHandleList(wire::Studio_System_GetBankList, system, array,
                           capacity, count);
}

FMOD_RESULT F_API FMOD_Studio_System_LookupID(FMOD_STUDIO_SYSTEM *system,
                                              const char *path, FMOD_GUID *id) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!path || !id) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_path = scope.dup_str(path);
    auto p_id   = scope.alloc<faux_wire_guid>();
    if (!g_path || !p_id) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_LookupID(h, g_path, p_id);
    if (r == FMOD_OK) {
        faux_wire_guid wg = ReadVal(p_id);
        memcpy(id, &wg, sizeof(*id));
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_LookupPath(FMOD_STUDIO_SYSTEM *system,
                                                const FMOD_GUID *id, char *path,
                                                int size, int *retrieved) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!id || size < 0 || (!path && size > 0)) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    faux_wire_guid wg{};
    memcpy(&wg, id, sizeof(wg));
    auto p_id = scope.in_pod(wg);
    if (!p_id) return FMOD_ERR_MEMORY;
    GuestPtr<char> g_buf(0);
    int32_t wire_size = 0;
    if (path && size > 0) {
        g_buf = scope.alloc<char>(static_cast<size_t>(size) + 1u);
        if (!g_buf) return FMOD_ERR_MEMORY;
        wire_size = static_cast<int32_t>(size);
    }
    GuestPtr<int32_t> p_ret(0);
    if (retrieved) {
        p_ret = scope.alloc<int32_t>();
        if (!p_ret) return FMOD_ERR_MEMORY;
    }

    int32_t r = wire::Studio_System_LookupPath(h, p_id, g_buf, wire_size, p_ret);
    if (r == FMOD_OK || r == FMOD_ERR_TRUNCATED) {
        if (path && size > 0) ReadCStr(g_buf, path, static_cast<size_t>(size));
        if (retrieved) *retrieved = ReadVal(p_ret);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_LoadBankFile(
    FMOD_STUDIO_SYSTEM *system, const char *filename,
    FMOD_STUDIO_LOAD_BANK_FLAGS flags, FMOD_STUDIO_BANK **bank) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!filename) return FMOD_ERR_INVALID_PARAM;
    if (bank) *bank = nullptr;

    int32_t r = FMOD_ERR_INTERNAL;
    {
        ApiScope scope;
        auto g_fn  = scope.dup_str(filename);
        auto p_out = scope.alloc<GuestHandle<FMOD_STUDIO_BANK>>();
        if (!g_fn || !p_out) return FMOD_ERR_MEMORY;
        if (wire::Studio_System_LoadBankFile.raw(&r, h, g_fn,
                                            static_cast<uint32_t>(flags),
                                            p_out) != 0) {
            return FMOD_ERR_INTERNAL;
        }
        if (r == FMOD_OK) {
            if (bank) *bank = ReadVal(p_out).to_host();
            return FMOD_OK;
        }
    }

    /* Fallback only when WASI cannot find the file (e.g. missing/mismatched fs_root) */
    if (r == FMOD_ERR_FILE_NOTFOUND) {
        void *host_data = nullptr;
        uint32_t host_len = 0;
        if (ReadHostFileAll(filename, &host_data, &host_len) == 0) {
            Log(kLogWarn,
                "LoadBankFile: WASI could not open '%s', falling back to host read",
                filename);
            ApiScope scope;
            FMOD_RESULT mr = LoadBankPointTracked(
                h, host_data, host_len, static_cast<uint32_t>(flags), bank);
            free(host_data);
            return mr;
        }
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_LoadBankMemory(
    FMOD_STUDIO_SYSTEM *system, const char *buffer, int length,
    FMOD_STUDIO_LOAD_MEMORY_MODE mode, FMOD_STUDIO_LOAD_BANK_FLAGS flags,
    FMOD_STUDIO_BANK **bank) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!buffer || length <= 0) return FMOD_ERR_INVALID_PARAM;
    UNUSED(mode); /* Always use tracked 32B-aligned LOAD_MEMORY_POINT in Guest */

    ApiScope scope;
    return LoadBankPointTracked(h, buffer, static_cast<uint32_t>(length),
                                static_cast<uint32_t>(flags), bank);
}

FMOD_RESULT F_API FMOD_Studio_System_GetNumListeners(FMOD_STUDIO_SYSTEM *system,
                                                     int *numlisteners) {
    return StudioGet1<int32_t>(wire::Studio_System_GetNumListeners, system, numlisteners);
}

FMOD_RESULT F_API FMOD_Studio_System_SetNumListeners(FMOD_STUDIO_SYSTEM *system,
                                                     int numlisteners) {
    return StudioSet1<int32_t>(wire::Studio_System_SetNumListeners, system, numlisteners);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_System_GetListenerAttributes(
    FMOD_STUDIO_SYSTEM *system, int index, FMOD_3D_ATTRIBUTES *attributes,
    FMOD_VECTOR *attenuationposition) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!attributes) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_attr  = scope.alloc<faux_wire_3d_attributes>();
    auto p_atten = attenuationposition ? scope.alloc<faux_wire_vec3>()
                                       : GuestPtr<faux_wire_vec3>(0);
    if (!p_attr || (attenuationposition && !p_atten)) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetListenerAttributes(
        h, static_cast<int32_t>(index), p_attr, p_atten);
    if (r == FMOD_OK) {
        faux_wire_3d_attributes wa = ReadVal(p_attr);
        memcpy(attributes, &wa, sizeof(*attributes));
        if (attenuationposition) {
            faux_wire_vec3 wv = ReadVal(p_atten);
            memcpy(attenuationposition, &wv, sizeof(*attenuationposition));
        }
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_SetListenerAttributes(
    FMOD_STUDIO_SYSTEM *system, int index, const FMOD_3D_ATTRIBUTES *attributes,
    const FMOD_VECTOR *attenuationposition) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!attributes) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    faux_wire_3d_attributes wa{};
    memcpy(&wa, attributes, sizeof(wa));
    auto p_attr = scope.in_pod(wa);
    GuestPtr<faux_wire_vec3> p_atten(0);
    if (attenuationposition) {
        faux_wire_vec3 wv{};
        memcpy(&wv, attenuationposition, sizeof(wv));
        p_atten = scope.in_pod(wv);
        if (!p_atten) return FMOD_ERR_MEMORY;
    }
    if (!p_attr) return FMOD_ERR_MEMORY;
    return static_cast<FMOD_RESULT>(
        wire::Studio_System_SetListenerAttributes(
            h, static_cast<int32_t>(index), p_attr, p_atten));
}
#else
FMOD_RESULT F_API FMOD_Studio_System_GetListenerAttributes(
    FMOD_STUDIO_SYSTEM *system, int index, FMOD_3D_ATTRIBUTES *attributes) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!attributes) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_attr = scope.alloc<faux_wire_3d_attributes>();
    if (!p_attr) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetListenerAttributes(
        h, static_cast<int32_t>(index), p_attr, GuestPtr<faux_wire_vec3>(0));
    if (r == FMOD_OK) {
        faux_wire_3d_attributes wa = ReadVal(p_attr);
        memcpy(attributes, &wa, sizeof(*attributes));
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_SetListenerAttributes(
    FMOD_STUDIO_SYSTEM *system, int index, FMOD_3D_ATTRIBUTES *attributes) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!attributes) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    faux_wire_3d_attributes wa{};
    memcpy(&wa, attributes, sizeof(wa));
    auto p_attr = scope.in_pod(wa);
    if (!p_attr) return FMOD_ERR_MEMORY;
    return static_cast<FMOD_RESULT>(
        wire::Studio_System_SetListenerAttributes(
            h, static_cast<int32_t>(index), p_attr, GuestPtr<const faux_wire_vec3>(0)));
}
#endif

FMOD_RESULT F_API FMOD_Studio_System_GetListenerWeight(
    FMOD_STUDIO_SYSTEM *system, int index, float *weight) {
    return StudioGetIndexed1<float>(wire::Studio_System_GetListenerWeight,
                                    system, index, weight);
}

FMOD_RESULT F_API FMOD_Studio_System_SetListenerWeight(
    FMOD_STUDIO_SYSTEM *system, int index, float weight) {
    return StudioSetIndexed1<float>(wire::Studio_System_SetListenerWeight,
                                    system, index, weight);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_System_GetCPUUsage(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_CPU_USAGE *usage,
    FMOD_CPU_USAGE *usage_core) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_u = scope.alloc<faux_wire_cpu_usage>();
    if (!p_u) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetCPUUsage(h, p_u);
    if (r == FMOD_OK) {
        faux_wire_cpu_usage u = ReadVal(p_u);
        if (usage) {
            memset(usage, 0, sizeof(*usage));
            usage->update = u.studio;
        }
        if (usage_core) {
            memset(usage_core, 0, sizeof(*usage_core));
            usage_core->dsp = u.dsp;
            usage_core->stream = u.stream;
            usage_core->geometry = u.geometry;
            usage_core->update = u.update;
            usage_core->convolution1 = u.convolution1;
            usage_core->convolution2 = u.convolution2;
        }
    }
    return static_cast<FMOD_RESULT>(r);
}
#else
FMOD_RESULT F_API FMOD_Studio_System_GetCPUUsage(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_CPU_USAGE *usage) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!usage) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_u = scope.alloc<faux_wire_cpu_usage>();
    if (!p_u) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetCPUUsage(h, p_u);
    if (r == FMOD_OK) {
        faux_wire_cpu_usage u = ReadVal(p_u);
        usage->dspusage = u.dsp;
        usage->streamusage = u.stream;
        usage->geometryusage = u.geometry;
        usage->updateusage = u.update;
        usage->studiousage = u.studio;
    }
    return static_cast<FMOD_RESULT>(r);
}
#endif

FMOD_RESULT F_API FMOD_Studio_System_GetBufferUsage(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_BUFFER_USAGE *usage) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!usage) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_u = scope.alloc<faux_wire_buffer_usage>();
    if (!p_u) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetBufferUsage(h, p_u);
    if (r == FMOD_OK) {
        faux_wire_buffer_usage wu = ReadVal(p_u);
        memcpy(usage, &wu, sizeof(*usage));
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_ResetBufferUsage(
    FMOD_STUDIO_SYSTEM *system) {
    return StudioCall0(wire::Studio_System_ResetBufferUsage, system);
}

FMOD_RESULT F_API FMOD_Studio_System_SetUserData(FMOD_STUDIO_SYSTEM *system,
                                                 void *userdata) {
    return StudioSetUserData(system, userdata);
}

FMOD_RESULT F_API FMOD_Studio_System_GetUserData(FMOD_STUDIO_SYSTEM *system,
                                                 void **userdata) {
    return StudioGetUserData(system, userdata);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_System_GetParameterByName(
    FMOD_STUDIO_SYSTEM *system, const char *name, float *value,
    float *finalvalue) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_name = scope.dup_str(name);
    auto p_v    = scope.alloc<float>();
    auto p_fv   = scope.alloc<float>();
    if (!g_name || !p_v || !p_fv) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetParameterByName(h, g_name, p_v, p_fv);
    if (r == FMOD_OK) {
        if (value) *value = ReadVal(p_v);
        if (finalvalue) *finalvalue = ReadVal(p_fv);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_SetParameterByName(
    FMOD_STUDIO_SYSTEM *system, const char *name, float value,
    FMOD_BOOL ignoreseekspeed) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_name = scope.dup_str(name);
    if (!g_name) return FMOD_ERR_MEMORY;
    return static_cast<FMOD_RESULT>(
        wire::Studio_System_SetParameterByName(h, g_name, value,
                                       static_cast<int32_t>(ignoreseekspeed)));
}

FMOD_RESULT F_API FMOD_Studio_System_SetParameterByNameWithLabel(
    FMOD_STUDIO_SYSTEM *system, const char *name, const char *label,
    FMOD_BOOL ignoreseekspeed) {
    UNUSED(system, name, label, ignoreseekspeed);
    return Reject("FMOD_Studio_System_SetParameterByNameWithLabel",
                  "labeled global parameter");
}

FMOD_RESULT F_API FMOD_Studio_System_GetParameterByID(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_PARAMETER_ID id, float *value,
    float *finalvalue) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v  = scope.alloc<float>();
    auto p_fv = scope.alloc<float>();
    if (!p_v || !p_fv) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetParameterByID(h, id.data1, id.data2, p_v, p_fv);
    if (r == FMOD_OK) {
        if (value) *value = ReadVal(p_v);
        if (finalvalue) *finalvalue = ReadVal(p_fv);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_SetParameterByID(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_PARAMETER_ID id, float value,
    FMOD_BOOL ignoreseekspeed) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::Studio_System_SetParameterByID(h, id.data1, id.data2, value,
                                     static_cast<int32_t>(ignoreseekspeed)));
}

FMOD_RESULT F_API FMOD_Studio_System_SetParameterByIDWithLabel(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_PARAMETER_ID id, const char *label,
    FMOD_BOOL ignoreseekspeed) {
    UNUSED(system, id, label, ignoreseekspeed);
    return Reject("FMOD_Studio_System_SetParameterByIDWithLabel",
                  "labeled global parameter");
}

FMOD_RESULT F_API FMOD_Studio_System_SetParametersByIDs(
    FMOD_STUDIO_SYSTEM *system, const FMOD_STUDIO_PARAMETER_ID *ids,
    float *values, int count, FMOD_BOOL ignoreseekspeed) {
    if (!ids || !values || count <= 0) return FMOD_ERR_INVALID_PARAM;
    for (int i = 0; i < count; i++) {
        FMOD_RESULT r = FMOD_Studio_System_SetParameterByID(
            system, ids[i], values[i], ignoreseekspeed);
        if (r != FMOD_OK) return r;
    }
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_System_GetParameterDescriptionByName(
    FMOD_STUDIO_SYSTEM *system, const char *name,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name || !parameter) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_name = scope.dup_str(name);
    auto p_out  = scope.alloc<faux_wire_param_desc>();
    if (!g_name || !p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetParameterDescriptionByName(h, g_name, p_out);
    if (r == FMOD_OK) FillHostParamDesc(ReadVal(p_out), parameter);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_GetParameterDescriptionByID(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_PARAMETER_ID id,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    auto h = RequireHandle(system);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!parameter) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_out = scope.alloc<faux_wire_param_desc>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_System_GetParameterDescriptionByID(h, id.data1, id.data2, p_out);
    if (r == FMOD_OK) FillHostParamDesc(ReadVal(p_out), parameter);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_System_GetParameterLabelByName(
    FMOD_STUDIO_SYSTEM *system, const char *name, int labelindex, char *label,
    int size, int *retrieved) {
    UNUSED(system, name, labelindex, label, size, retrieved);
    return Reject("FMOD_Studio_System_GetParameterLabelByName", "parameter labels");
}

FMOD_RESULT F_API FMOD_Studio_System_GetParameterLabelByID(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_PARAMETER_ID id, int labelindex,
    char *label, int size, int *retrieved) {
    UNUSED(system, id, labelindex, label, size, retrieved);
    return Reject("FMOD_Studio_System_GetParameterLabelByID", "parameter labels");
}

FMOD_RESULT F_API FMOD_Studio_System_GetParameterDescriptionCount(
    FMOD_STUDIO_SYSTEM *system, int *count) {
    UNUSED(system, count);
    return Reject("FMOD_Studio_System_GetParameterDescriptionCount", "global param list");
}

FMOD_RESULT F_API FMOD_Studio_System_GetParameterDescriptionList(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_PARAMETER_DESCRIPTION *array,
    int capacity, int *count) {
    UNUSED(system, array, capacity, count);
    return Reject("FMOD_Studio_System_GetParameterDescriptionList", "global param list");
}

FMOD_RESULT F_API FMOD_Studio_System_GetMemoryUsage(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_MEMORY_USAGE *memoryusage) {
    UNUSED(system, memoryusage);
    return Reject("FMOD_Studio_System_GetMemoryUsage", "studio memory usage");
}
#endif

/* Studio::System boundary rejects */
FMOD_RESULT F_API FMOD_Studio_System_SetCallback(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_SYSTEM_CALLBACK callback,
    FMOD_STUDIO_SYSTEM_CALLBACK_TYPE callbackmask) {
    UNUSED(system, callback, callbackmask);
    return Reject("FMOD_Studio_System_SetCallback", "native callback");
}

FMOD_RESULT F_API FMOD_Studio_System_RegisterPlugin(
    FMOD_STUDIO_SYSTEM *system, const FMOD_DSP_DESCRIPTION *description) {
    UNUSED(system, description);
    return Reject("FMOD_Studio_System_RegisterPlugin", "DSP plugin struct");
}

FMOD_RESULT F_API FMOD_Studio_System_UnregisterPlugin(
    FMOD_STUDIO_SYSTEM *system, const char *name) {
    UNUSED(system, name);
    return Reject("FMOD_Studio_System_UnregisterPlugin", "DSP plugin struct");
}

FMOD_RESULT F_API FMOD_Studio_System_GetAdvancedSettings(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_ADVANCEDSETTINGS *settings) {
    UNUSED(system, settings);
    return Reject("FMOD_Studio_System_GetAdvancedSettings",
                  "FMOD_STUDIO_ADVANCEDSETTINGS contains pointers");
}

FMOD_RESULT F_API FMOD_Studio_System_SetAdvancedSettings(
    FMOD_STUDIO_SYSTEM *system, FMOD_STUDIO_ADVANCEDSETTINGS *settings) {
    UNUSED(system, settings);
    return Reject("FMOD_Studio_System_SetAdvancedSettings",
                  "FMOD_STUDIO_ADVANCEDSETTINGS contains pointers");
}

FMOD_RESULT F_API FMOD_Studio_System_LoadBankCustom(
    FMOD_STUDIO_SYSTEM *system, const FMOD_STUDIO_BANK_INFO *info,
    FMOD_STUDIO_LOAD_BANK_FLAGS flags, FMOD_STUDIO_BANK **bank) {
    UNUSED(system, info, flags, bank);
    return Reject("FMOD_Studio_System_LoadBankCustom", "native file callbacks");
}

FMOD_RESULT F_API FMOD_Studio_System_GetSoundInfo(
    FMOD_STUDIO_SYSTEM *system, const char *key, FMOD_STUDIO_SOUND_INFO *info) {
    UNUSED(system, key, info);
    return Reject("FMOD_Studio_System_GetSoundInfo",
                  "FMOD_STUDIO_SOUND_INFO contains pointers");
}

FMOD_RESULT F_API FMOD_Studio_System_StartCommandCapture(
    FMOD_STUDIO_SYSTEM *system, const char *filename,
    FMOD_STUDIO_COMMANDCAPTURE_FLAGS flags) {
    UNUSED(system, filename, flags);
    return Reject("FMOD_Studio_System_StartCommandCapture", "diagnostic only");
}

FMOD_RESULT F_API FMOD_Studio_System_StopCommandCapture(
    FMOD_STUDIO_SYSTEM *system) {
    UNUSED(system);
    return Reject("FMOD_Studio_System_StopCommandCapture", "diagnostic only");
}

FMOD_RESULT F_API FMOD_Studio_System_LoadCommandReplay(
    FMOD_STUDIO_SYSTEM *system, const char *filename,
    FMOD_STUDIO_COMMANDREPLAY_FLAGS flags, FMOD_STUDIO_COMMANDREPLAY **replay) {
    UNUSED(system, filename, flags, replay);
    return Reject("FMOD_Studio_System_LoadCommandReplay", "diagnostic only");
}

/* ------------------------------------------------------------------ */
/* Studio Bank                                                        */
/* ------------------------------------------------------------------ */

FMOD_BOOL F_API FMOD_Studio_Bank_IsValid(FMOD_STUDIO_BANK *bank) {
    return StudioIsValid(wire::Studio_Bank_IsValid, bank);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetID(FMOD_STUDIO_BANK *bank,
                                         FMOD_GUID *id) {
    return StudioGetID(wire::Studio_Bank_GetID, bank, id);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetPath(FMOD_STUDIO_BANK *bank, char *path,
                                           int size, int *retrieved) {
    return StudioGetPath(wire::Studio_Bank_GetPath, bank, path, size, retrieved);
}

FMOD_RESULT F_API FMOD_Studio_Bank_Unload(FMOD_STUDIO_BANK *bank) {
    auto h = RequireHandle(bank);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    ReclaimObjectUserData(h);
    int32_t r;
    {
        ApiScope scope;
        r = wire::Studio_Bank_Unload(h);
        if (r == FMOD_OK && HasBankMemory(h)) {
            /* Flush queued unload commands before freeing LOAD_MEMORY_POINT
             * guest memory (async Studio thread & SYNCHRONOUS_UPDATE). */
            GuestHandle<FMOD_STUDIO_SYSTEM> sys = CurrentStudioSystem();
            if (sys) {
                wire::Studio_System_FlushCommands(sys);
            }
            ReleaseBankMemory(h);
        }
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_Bank_LoadSampleData(FMOD_STUDIO_BANK *bank) {
    return StudioCall0(wire::Studio_Bank_LoadSampleData, bank);
}

FMOD_RESULT F_API FMOD_Studio_Bank_UnloadSampleData(FMOD_STUDIO_BANK *bank) {
    return StudioCall0(wire::Studio_Bank_UnloadSampleData, bank);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetLoadingState(
    FMOD_STUDIO_BANK *bank, FMOD_STUDIO_LOADING_STATE *state) {
    return StudioGet1<int32_t>(wire::Studio_Bank_GetLoadingState, bank, state);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetSampleLoadingState(
    FMOD_STUDIO_BANK *bank, FMOD_STUDIO_LOADING_STATE *state) {
    return StudioGet1<int32_t>(wire::Studio_Bank_GetSampleLoadingState, bank, state);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetStringCount(FMOD_STUDIO_BANK *bank,
                                                  int *count) {
    return StudioGet1<int32_t>(wire::Studio_Bank_GetStringCount, bank, count);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetStringInfo(
    FMOD_STUDIO_BANK *bank, int index, FMOD_GUID *id, char *path, int size,
    int *retrieved) {
    auto h = RequireHandle(bank);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (size < 0 || (!path && size > 0)) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    GuestPtr<faux_wire_guid> p_id(0);
    if (id) {
        p_id = scope.alloc<faux_wire_guid>();
        if (!p_id) return FMOD_ERR_MEMORY;
    }
    GuestPtr<char> g_buf(0);
    int32_t wire_size = 0;
    if (path && size > 0) {
        g_buf = scope.alloc<char>(static_cast<size_t>(size) + 1u);
        if (!g_buf) return FMOD_ERR_MEMORY;
        wire_size = static_cast<int32_t>(size);
    }
    GuestPtr<int32_t> p_ret(0);
    if (retrieved) {
        p_ret = scope.alloc<int32_t>();
        if (!p_ret) return FMOD_ERR_MEMORY;
    }

    int32_t r = wire::Studio_Bank_GetStringInfo(
        h, static_cast<int32_t>(index), p_id, g_buf, wire_size, p_ret);
    if (r == FMOD_OK || r == FMOD_ERR_TRUNCATED) {
        if (id) {
            faux_wire_guid wg = ReadVal(p_id);
            memcpy(id, &wg, sizeof(*id));
        }
        if (path && size > 0) ReadCStr(g_buf, path, static_cast<size_t>(size));
        if (retrieved) *retrieved = ReadVal(p_ret);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetEventCount(FMOD_STUDIO_BANK *bank,
                                                 int *count) {
    return StudioGet1<int32_t>(wire::Studio_Bank_GetEventCount, bank, count);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetEventList(
    FMOD_STUDIO_BANK *bank, FMOD_STUDIO_EVENTDESCRIPTION **array, int capacity,
    int *count) {
    return FetchHandleList(wire::Studio_Bank_GetEventList, bank, array, capacity, count);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetBusCount(FMOD_STUDIO_BANK *bank,
                                               int *count) {
    return StudioGet1<int32_t>(wire::Studio_Bank_GetBusCount, bank, count);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetBusList(FMOD_STUDIO_BANK *bank,
                                              FMOD_STUDIO_BUS **array,
                                              int capacity, int *count) {
    return FetchHandleList(wire::Studio_Bank_GetBusList, bank, array, capacity, count);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetVCACount(FMOD_STUDIO_BANK *bank,
                                               int *count) {
    return StudioGet1<int32_t>(wire::Studio_Bank_GetVCACount, bank, count);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetVCAList(FMOD_STUDIO_BANK *bank,
                                              FMOD_STUDIO_VCA **array,
                                              int capacity, int *count) {
    return FetchHandleList(wire::Studio_Bank_GetVCAList, bank, array, capacity, count);
}

FMOD_RESULT F_API FMOD_Studio_Bank_GetUserData(FMOD_STUDIO_BANK *bank,
                                               void **userdata) {
    return StudioGetUserData(bank, userdata);
}

FMOD_RESULT F_API FMOD_Studio_Bank_SetUserData(FMOD_STUDIO_BANK *bank,
                                               void *userdata) {
    return StudioSetUserData(bank, userdata);
}

/* ------------------------------------------------------------------ */
/* Studio EventDescription                                            */
/* ------------------------------------------------------------------ */

FMOD_BOOL F_API FMOD_Studio_EventDescription_IsValid(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription) {
    return StudioIsValid(wire::Studio_EventDescription_IsValid, eventdescription);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetID(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_GUID *id) {
    return StudioGetID(wire::Studio_EventDescription_GetID, eventdescription, id);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetPath(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, char *path, int size,
    int *retrieved) {
    return StudioGetPath(wire::Studio_EventDescription_GetPath,
                         eventdescription, path, size, retrieved);
}

static FMOD_RESULT EventDescGetParamCountInternal(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int *count) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_GetParameterDescriptionCount,
                               eventdescription, count);
}

static FMOD_RESULT EventDescGetParamByIndexInternal(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int index,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    auto h = RequireHandle(eventdescription);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!parameter) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_out = scope.alloc<faux_wire_param_desc>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventDescription_GetParameterDescriptionByIndex(h, static_cast<int32_t>(index), p_out);
    if (r == FMOD_OK) FillHostParamDesc(ReadVal(p_out), parameter);
    return static_cast<FMOD_RESULT>(r);
}

static FMOD_RESULT EventDescGetParamByNameInternal(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, const char *name,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    auto h = RequireHandle(eventdescription);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name || !parameter) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_name = scope.dup_str(name);
    auto p_out  = scope.alloc<faux_wire_param_desc>();
    if (!g_name || !p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventDescription_GetParameterDescriptionByName(h, g_name, p_out);
    if (r == FMOD_OK) FillHostParamDesc(ReadVal(p_out), parameter);
    return static_cast<FMOD_RESULT>(r);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterDescriptionCount(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int *count) {
    return EventDescGetParamCountInternal(eventdescription, count);
}
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterDescriptionByIndex(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int index,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    return EventDescGetParamByIndexInternal(eventdescription, index, parameter);
}
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterDescriptionByName(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, const char *name,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    return EventDescGetParamByNameInternal(eventdescription, name, parameter);
}
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterDescriptionByID(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_STUDIO_PARAMETER_ID id,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    auto h = RequireHandle(eventdescription);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!parameter) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_out = scope.alloc<faux_wire_param_desc>();
    if (!p_out) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventDescription_GetParameterDescriptionByID(h, id.data1, id.data2, p_out);
    if (r == FMOD_OK) FillHostParamDesc(ReadVal(p_out), parameter);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterLabelByIndex(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int index, int labelindex,
    char *label, int size, int *retrieved) {
    UNUSED(eventdescription, index, labelindex, label, size, retrieved);
    return Reject("FMOD_Studio_EventDescription_GetParameterLabelByIndex",
                  "parameter labels");
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterLabelByName(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, const char *name,
    int labelindex, char *label, int size, int *retrieved) {
    UNUSED(eventdescription, name, labelindex, label, size, retrieved);
    return Reject("FMOD_Studio_EventDescription_GetParameterLabelByName",
                  "parameter labels");
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterLabelByID(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_STUDIO_PARAMETER_ID id,
    int labelindex, char *label, int size, int *retrieved) {
    UNUSED(eventdescription, id, labelindex, label, size, retrieved);
    return Reject("FMOD_Studio_EventDescription_GetParameterLabelByID",
                  "parameter labels");
}
#else
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterCount(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int *count) {
    return EventDescGetParamCountInternal(eventdescription, count);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameterByIndex(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int index,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    return EventDescGetParamByIndexInternal(eventdescription, index, parameter);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetParameter(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, const char *name,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *parameter) {
    return EventDescGetParamByNameInternal(eventdescription, name, parameter);
}
#endif

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetLength(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int *length) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_GetLength,
                               eventdescription, length);
}

static FMOD_RESULT EventDescMinMaxInternal(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, float *min_out,
    float *max_out) {
    return StudioGet2<float>(wire::Studio_EventDescription_GetMinMaxDistance,
                             eventdescription, min_out, max_out);
}

#if FMOD_VERSION >= 0x00020400
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetMinMaxDistance(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, float *min, float *max,
    bool includeOverrides) {
    UNUSED(includeOverrides);
    return EventDescMinMaxInternal(eventdescription, min, max);
}
#elif FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetMinMaxDistance(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, float *min, float *max) {
    return EventDescMinMaxInternal(eventdescription, min, max);
}
#else
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetMinimumDistance(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, float *distance) {
    return EventDescMinMaxInternal(eventdescription, distance, nullptr);
}
FMOD_RESULT F_API FMOD_Studio_EventDescription_GetMaximumDistance(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, float *distance) {
    return EventDescMinMaxInternal(eventdescription, nullptr, distance);
}
#endif

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetSoundSize(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, float *size) {
    return StudioGet1<float>(wire::Studio_EventDescription_GetSoundSize,
                             eventdescription, size);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_IsSnapshot(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_BOOL *snapshot) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_IsSnapshot,
                               eventdescription, snapshot);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_IsOneshot(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_BOOL *oneshot) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_IsOneshot,
                               eventdescription, oneshot);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_IsStream(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_BOOL *isStream) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_IsStream,
                               eventdescription, isStream);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_Is3D(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_BOOL *is3D) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_Is3D,
                               eventdescription, is3D);
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_EventDescription_IsDopplerEnabled(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_BOOL *doppler) {
    auto h = RequireHandle(eventdescription);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (doppler) *doppler = 0;
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_HasSustainPoint(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_BOOL *sustainPoint) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_HasSustainPoint,
                               eventdescription, sustainPoint);
}
#else
FMOD_RESULT F_API FMOD_Studio_EventDescription_HasCue(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, FMOD_BOOL *cue) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_HasSustainPoint,
                               eventdescription, cue);
}
#endif

FMOD_RESULT F_API FMOD_Studio_EventDescription_CreateInstance(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription,
    FMOD_STUDIO_EVENTINSTANCE **instance) {
    return StudioGetHandle(wire::Studio_EventDescription_CreateInstance,
                           eventdescription, instance);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetInstanceCount(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int *count) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_GetInstanceCount,
                               eventdescription, count);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetInstanceList(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription,
    FMOD_STUDIO_EVENTINSTANCE **array, int capacity, int *count) {
    return FetchHandleList(wire::Studio_EventDescription_GetInstanceList,
                           eventdescription, array, capacity, count);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_LoadSampleData(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription) {
    return StudioCall0(wire::Studio_EventDescription_LoadSampleData, eventdescription);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_UnloadSampleData(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription) {
    return StudioCall0(wire::Studio_EventDescription_UnloadSampleData, eventdescription);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetSampleLoadingState(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription,
    FMOD_STUDIO_LOADING_STATE *state) {
    return StudioGet1<int32_t>(wire::Studio_EventDescription_GetSampleLoadingState,
                               eventdescription, state);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_ReleaseAllInstances(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription) {
    auto h = RequireHandle(eventdescription);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    /* Reclaim generation-counted Host userdata slots for all live instances */
    int count = 0;
    if (FMOD_Studio_EventDescription_GetInstanceCount(eventdescription, &count) == FMOD_OK &&
        count > 0) {
        auto **insts = static_cast<FMOD_STUDIO_EVENTINSTANCE **>(
            malloc(static_cast<size_t>(count) * sizeof(void *)));
        if (insts) {
            int got = 0;
            if (FMOD_Studio_EventDescription_GetInstanceList(
                    eventdescription, insts, count, &got) == FMOD_OK) {
                int lim = std::min(got, count);
                for (int i = 0; i < lim; i++) {
                    if (auto ih = RequireHandle(insts[i])) {
                        ReclaimObjectUserData(ih);
                        ReclaimSynthParams(ih);
                    }
                }
            }
            free(insts);
        }
    }

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::Studio_EventDescription_ReleaseAllInstances(h));
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_SetCallback(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription,
    FMOD_STUDIO_EVENT_CALLBACK callback,
    FMOD_STUDIO_EVENT_CALLBACK_TYPE callbackmask) {
    UNUSED(eventdescription, callback, callbackmask);
    return Reject("FMOD_Studio_EventDescription_SetCallback", "native callback");
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetUserData(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, void **userdata) {
    return StudioGetUserData(eventdescription, userdata);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_SetUserData(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, void *userdata) {
    return StudioSetUserData(eventdescription, userdata);
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetUserPropertyCount(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int *count) {
    UNUSED(eventdescription, count);
    return Reject("FMOD_Studio_EventDescription_GetUserPropertyCount",
                  "FMOD_STUDIO_USER_PROPERTY contains pointers");
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetUserPropertyByIndex(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, int index,
    FMOD_STUDIO_USER_PROPERTY *property) {
    UNUSED(eventdescription, index, property);
    return Reject("FMOD_Studio_EventDescription_GetUserPropertyByIndex",
                  "FMOD_STUDIO_USER_PROPERTY contains pointers");
}

FMOD_RESULT F_API FMOD_Studio_EventDescription_GetUserProperty(
    FMOD_STUDIO_EVENTDESCRIPTION *eventdescription, const char *name,
    FMOD_STUDIO_USER_PROPERTY *property) {
    UNUSED(eventdescription, name, property);
    return Reject("FMOD_Studio_EventDescription_GetUserProperty",
                  "FMOD_STUDIO_USER_PROPERTY contains pointers");
}

/* ------------------------------------------------------------------ */
/* Studio EventInstance                                               */
/* ------------------------------------------------------------------ */

FMOD_BOOL F_API FMOD_Studio_EventInstance_IsValid(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance) {
    return StudioIsValid(wire::Studio_EventInstance_IsValid, eventinstance);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetDescription(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance,
    FMOD_STUDIO_EVENTDESCRIPTION **description) {
    return StudioGetHandle(wire::Studio_EventInstance_GetDescription,
                           eventinstance, description);
}

#if FMOD_VERSION >= 0x00020300
FMOD_RESULT F_API FMOD_Studio_EventInstance_GetSystem(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_STUDIO_SYSTEM **system) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!system) return FMOD_ERR_INVALID_PARAM;
    *system = GuestHandle<FMOD_STUDIO_SYSTEM>(CurrentStudioSystem()).to_host();
    return FMOD_OK;
}
#endif

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetVolume(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, float *volume,
    float *finalvolume) {
    return StudioGet2<float>(wire::Studio_EventInstance_GetVolume,
                             eventinstance, volume, finalvolume);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetVolume(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, float volume) {
    return StudioSet1<float>(wire::Studio_EventInstance_SetVolume,
                             eventinstance, volume);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetPitch(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, float *pitch, float *finalpitch) {
    return StudioGet2<float>(wire::Studio_EventInstance_GetPitch,
                             eventinstance, pitch, finalpitch);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetPitch(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, float pitch) {
    return StudioSet1<float>(wire::Studio_EventInstance_SetPitch,
                             eventinstance, pitch);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_Get3DAttributes(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_3D_ATTRIBUTES *attributes) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!attributes) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto p_attr = scope.alloc<faux_wire_3d_attributes>();
    if (!p_attr) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_Get3DAttributes(h, p_attr);
    if (r == FMOD_OK) {
        faux_wire_3d_attributes wa = ReadVal(p_attr);
        memcpy(attributes, &wa, sizeof(*attributes));
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_Set3DAttributes(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_3D_ATTRIBUTES *attributes) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!attributes) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    faux_wire_3d_attributes wa{};
    memcpy(&wa, attributes, sizeof(wa));
    auto p_attr = scope.in_pod(wa);
    if (!p_attr) return FMOD_ERR_MEMORY;
    return static_cast<FMOD_RESULT>(wire::Studio_EventInstance_Set3DAttributes(h, p_attr));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetListenerMask(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, unsigned int *mask) {
    return StudioGet1<uint32_t>(wire::Studio_EventInstance_GetListenerMask,
                                eventinstance, mask);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetListenerMask(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, unsigned int mask) {
    return StudioSet1<uint32_t>(wire::Studio_EventInstance_SetListenerMask,
                                eventinstance, mask);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetProperty(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_STUDIO_EVENT_PROPERTY index,
    float *value) {
    return StudioGetIndexed1<float>(wire::Studio_EventInstance_GetProperty,
                                    eventinstance, index, value);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetProperty(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_STUDIO_EVENT_PROPERTY index,
    float value) {
    return StudioSetIndexed1<float>(wire::Studio_EventInstance_SetProperty,
                                    eventinstance, index, value);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetReverbLevel(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int index, float *level) {
    return StudioGetIndexed1<float>(wire::Studio_EventInstance_GetReverbLevel,
                                    eventinstance, index, level);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetReverbLevel(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int index, float level) {
    return StudioSetIndexed1<float>(wire::Studio_EventInstance_SetReverbLevel,
                                    eventinstance, index, level);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetPaused(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_BOOL *paused) {
    return StudioGet1<int32_t>(wire::Studio_EventInstance_GetPaused,
                               eventinstance, paused);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetPaused(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_BOOL paused) {
    return StudioSet1<int32_t>(wire::Studio_EventInstance_SetPaused,
                               eventinstance, paused);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_Start(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance) {
    return StudioCall0(wire::Studio_EventInstance_Start, eventinstance);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_Stop(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_STUDIO_STOP_MODE mode) {
    return StudioSet1<int32_t>(wire::Studio_EventInstance_Stop,
                               eventinstance, ToWireStopMode(mode));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetTimelinePosition(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int *position) {
    return StudioGet1<int32_t>(wire::Studio_EventInstance_GetTimelinePosition,
                               eventinstance, position);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetTimelinePosition(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int position) {
    return StudioSet1<int32_t>(wire::Studio_EventInstance_SetTimelinePosition,
                               eventinstance, position);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetPlaybackState(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance,
    FMOD_STUDIO_PLAYBACK_STATE *state) {
    return StudioGet1<int32_t>(wire::Studio_EventInstance_GetPlaybackState,
                               eventinstance, state);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetChannelGroup(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_CHANNELGROUP **group) {
    return StudioGetHandle(wire::Studio_EventInstance_GetChannelGroup,
                           eventinstance, group);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_Release(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    ReclaimObjectUserData(h);
    ReclaimSynthParams(h);

    ApiScope scope;
    return static_cast<FMOD_RESULT>(wire::Studio_EventInstance_Release(h));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_IsVirtual(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_BOOL *virtualstate) {
    return StudioGet1<int32_t>(wire::Studio_EventInstance_IsVirtual,
                               eventinstance, virtualstate);
}

static FMOD_RESULT EventInstGetParamByNameInternal(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name, float *value,
    float *finalvalue) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_name = scope.dup_str(name);
    auto p_v    = scope.alloc<float>();
    auto p_fv   = scope.alloc<float>();
    if (!g_name || !p_v || !p_fv) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_GetParameterByName(h, g_name, p_v, p_fv);
    if (r == FMOD_OK) {
        if (value) *value = ReadVal(p_v);
        if (finalvalue) *finalvalue = ReadVal(p_fv);
    }
    return static_cast<FMOD_RESULT>(r);
}

static FMOD_RESULT EventInstSetParamByNameInternal(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name, float value,
    int32_t ignoreseek) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_name = scope.dup_str(name);
    if (!g_name) return FMOD_ERR_MEMORY;
    return static_cast<FMOD_RESULT>(
        wire::Studio_EventInstance_SetParameterByName(h, g_name, value, ignoreseek));
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_EventInstance_GetMinMaxDistance(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, float *min, float *max) {
    FMOD_STUDIO_EVENTDESCRIPTION *desc = nullptr;
    FMOD_RESULT r = FMOD_Studio_EventInstance_GetDescription(eventinstance, &desc);
    if (r != FMOD_OK || !desc) return r;
    return EventDescMinMaxInternal(desc, min, max);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetParameterByName(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name, float *value,
    float *finalvalue) {
    return EventInstGetParamByNameInternal(eventinstance, name, value, finalvalue);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParameterByName(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name, float value,
    FMOD_BOOL ignoreseekspeed) {
    return EventInstSetParamByNameInternal(eventinstance, name, value,
                                           static_cast<int32_t>(ignoreseekspeed));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParameterByNameWithLabel(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name,
    const char *label, FMOD_BOOL ignoreseekspeed) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name || !label) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_name  = scope.dup_str(name);
    auto g_label = scope.dup_str(label);
    if (!g_name || !g_label) return FMOD_ERR_MEMORY;
    return static_cast<FMOD_RESULT>(
        wire::Studio_EventInstance_SetParameterByNameWithLabel(
            h, g_name, g_label, static_cast<int32_t>(ignoreseekspeed)));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetParameterByID(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_STUDIO_PARAMETER_ID id,
    float *value, float *finalvalue) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v  = scope.alloc<float>();
    auto p_fv = scope.alloc<float>();
    if (!p_v || !p_fv) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_GetParameterByID(h, id.data1, id.data2, p_v, p_fv);
    if (r == FMOD_OK) {
        if (value) *value = ReadVal(p_v);
        if (finalvalue) *finalvalue = ReadVal(p_fv);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParameterByID(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_STUDIO_PARAMETER_ID id,
    float value, FMOD_BOOL ignoreseekspeed) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::Studio_EventInstance_SetParameterByID(h, id.data1, id.data2, value,
                                         static_cast<int32_t>(ignoreseekspeed)));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParameterByIDWithLabel(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, FMOD_STUDIO_PARAMETER_ID id,
    const char *label, FMOD_BOOL ignoreseekspeed) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!label) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    auto g_label = scope.dup_str(label);
    if (!g_label) return FMOD_ERR_MEMORY;
    return static_cast<FMOD_RESULT>(
        wire::Studio_EventInstance_SetParameterByIDWithLabel(
            h, id.data1, id.data2, g_label,
            static_cast<int32_t>(ignoreseekspeed)));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParametersByIDs(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance,
    const FMOD_STUDIO_PARAMETER_ID *ids, float *values, int count,
    FMOD_BOOL ignoreseekspeed) {
    if (!ids || !values || count <= 0) return FMOD_ERR_INVALID_PARAM;
    for (int i = 0; i < count; i++) {
        FMOD_RESULT r = FMOD_Studio_EventInstance_SetParameterByID(
            eventinstance, ids[i], values[i], ignoreseekspeed);
        if (r != FMOD_OK) return r;
    }
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_KeyOff(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance) {
    return StudioCall0(wire::Studio_EventInstance_KeyOff, eventinstance);
}

#if FMOD_VERSION >= 0x00020400
FMOD_RESULT F_API FMOD_Studio_EventInstance_AddAudioTableKey(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *key) {
    UNUSED(eventinstance, key);
    return Reject("FMOD_Studio_EventInstance_AddAudioTableKey", "audio table");
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_ClearAudioTableKeys(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance) {
    UNUSED(eventinstance);
    return Reject("FMOD_Studio_EventInstance_ClearAudioTableKeys", "audio table");
}
#endif

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetCPUUsage(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, unsigned int *exclusive,
    unsigned int *inclusive) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (exclusive) *exclusive = 0;
    if (inclusive) *inclusive = 0;
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetMemoryUsage(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance,
    FMOD_STUDIO_MEMORY_USAGE *memoryusage) {
    UNUSED(eventinstance, memoryusage);
    return Reject("FMOD_Studio_EventInstance_GetMemoryUsage", "memory usage");
}
#else
/* FMOD 1.10 EventInstance parameter and cue entry points */
FMOD_RESULT F_API FMOD_Studio_EventInstance_GetParameter(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name,
    FMOD_STUDIO_PARAMETERINSTANCE **parameter) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!name || !parameter) return FMOD_ERR_INVALID_PARAM;
    *parameter = nullptr;

    ApiScope scope;
    auto p_desc = scope.alloc<GuestHandle<FMOD_STUDIO_EVENTDESCRIPTION>>();
    auto g_name = scope.dup_str(name);
    auto p_pd   = scope.alloc<faux_wire_param_desc>();
    if (!p_desc || !g_name || !p_pd) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_GetDescription(h, p_desc);
    if (r != FMOD_OK) return static_cast<FMOD_RESULT>(r);
    r = wire::Studio_EventDescription_GetParameterDescriptionByName(ReadVal(p_desc), g_name, p_pd);
    if (r != FMOD_OK) return static_cast<FMOD_RESULT>(r);
    faux_wire_param_desc pd = ReadVal(p_pd);
    *parameter = AllocSynthParam(h, pd);
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetParameterByIndex(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int index,
    FMOD_STUDIO_PARAMETERINSTANCE **parameter) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (!parameter) return FMOD_ERR_INVALID_PARAM;
    *parameter = nullptr;

    ApiScope scope;
    auto p_desc = scope.alloc<GuestHandle<FMOD_STUDIO_EVENTDESCRIPTION>>();
    auto p_pd   = scope.alloc<faux_wire_param_desc>();
    if (!p_desc || !p_pd) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_GetDescription(h, p_desc);
    if (r != FMOD_OK) return static_cast<FMOD_RESULT>(r);
    r = wire::Studio_EventDescription_GetParameterDescriptionByIndex(ReadVal(p_desc),
                                            static_cast<int32_t>(index), p_pd);
    if (r != FMOD_OK) return static_cast<FMOD_RESULT>(r);
    faux_wire_param_desc pd = ReadVal(p_pd);
    *parameter = AllocSynthParam(h, pd);
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetParameterCount(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int *count) {
    FMOD_STUDIO_EVENTDESCRIPTION *desc = nullptr;
    FMOD_RESULT r = FMOD_Studio_EventInstance_GetDescription(eventinstance, &desc);
    if (r != FMOD_OK || !desc) return r;
    return EventDescGetParamCountInternal(desc, count);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetParameterValue(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name, float *value,
    float *finalvalue) {
    return EventInstGetParamByNameInternal(eventinstance, name, value, finalvalue);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParameterValue(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, const char *name, float value) {
    return EventInstSetParamByNameInternal(eventinstance, name, value, 0);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetParameterValueByIndex(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int index, float *value,
    float *finalvalue) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    auto p_v  = scope.alloc<float>();
    auto p_fv = scope.alloc<float>();
    if (!p_v || !p_fv) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_GetParameterValueByIndex(
        h, static_cast<int32_t>(index), p_v, p_fv);
    if (r == FMOD_OK) {
        if (value) *value = ReadVal(p_v);
        if (finalvalue) *finalvalue = ReadVal(p_fv);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParameterValueByIndex(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int index, float value) {
    auto h = RequireHandle(eventinstance);
    if (!h) return FMOD_ERR_INVALID_HANDLE;

    ApiScope scope;
    return static_cast<FMOD_RESULT>(
        wire::Studio_EventInstance_SetParameterValueByIndex(h, static_cast<int32_t>(index), value));
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetParameterValuesByIndices(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, int *indices, float *values,
    int count) {
    if (!indices || !values || count <= 0) return FMOD_ERR_INVALID_PARAM;
    for (int i = 0; i < count; i++) {
        FMOD_RESULT r = FMOD_Studio_EventInstance_SetParameterValueByIndex(
            eventinstance, indices[i], values[i]);
        if (r != FMOD_OK) return r;
    }
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_TriggerCue(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance) {
    return StudioCall0(wire::Studio_EventInstance_KeyOff, eventinstance);
}

FMOD_BOOL F_API FMOD_Studio_ParameterInstance_IsValid(
    FMOD_STUDIO_PARAMETERINSTANCE *parameterinstance) {
    ApiScope scope;
    const SynthParamEntry *e = LookupSynthParam(parameterinstance);
    if (!e) return 0;
    return wire::Studio_EventInstance_IsValid(e->event_inst);
}

FMOD_RESULT F_API FMOD_Studio_ParameterInstance_GetDescription(
    FMOD_STUDIO_PARAMETERINSTANCE *parameterinstance,
    FMOD_STUDIO_PARAMETER_DESCRIPTION *description) {
    if (!description) return FMOD_ERR_INVALID_PARAM;

    ApiScope scope;
    const SynthParamEntry *e = LookupSynthParam(parameterinstance);
    if (!e) return FMOD_ERR_INVALID_HANDLE;
    auto p_desc = scope.alloc<GuestHandle<FMOD_STUDIO_EVENTDESCRIPTION>>();
    auto p_pd   = scope.alloc<faux_wire_param_desc>();
    if (!p_desc || !p_pd) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_GetDescription(e->event_inst, p_desc);
    if (r != FMOD_OK) return static_cast<FMOD_RESULT>(r);
    r = wire::Studio_EventDescription_GetParameterDescriptionByID(ReadVal(p_desc), e->id.data1,
                                         e->id.data2, p_pd);
    if (r == FMOD_OK) {
        faux_wire_param_desc pd = ReadVal(p_pd);
        pd.index = e->index;
        FillHostParamDesc(pd, description);
    }
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_ParameterInstance_GetValue(
    FMOD_STUDIO_PARAMETERINSTANCE *parameterinstance, float *value) {
    ApiScope scope;
    const SynthParamEntry *e = LookupSynthParam(parameterinstance);
    if (!e) return FMOD_ERR_INVALID_HANDLE;
    auto p_v  = scope.alloc<float>();
    auto p_fv = scope.alloc<float>();
    if (!p_v || !p_fv) return FMOD_ERR_MEMORY;

    int32_t r = wire::Studio_EventInstance_GetParameterByID(
        e->event_inst, e->id.data1, e->id.data2, p_v, p_fv);
    if (r == FMOD_OK && value) *value = ReadVal(p_v);
    return static_cast<FMOD_RESULT>(r);
}

FMOD_RESULT F_API FMOD_Studio_ParameterInstance_SetValue(
    FMOD_STUDIO_PARAMETERINSTANCE *parameterinstance, float value) {
    ApiScope scope;
    const SynthParamEntry *e = LookupSynthParam(parameterinstance);
    if (!e) return FMOD_ERR_INVALID_HANDLE;
    return static_cast<FMOD_RESULT>(
        wire::Studio_EventInstance_SetParameterByID(
            e->event_inst, e->id.data1, e->id.data2, value, 0));
}
#endif

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetCallback(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance,
    FMOD_STUDIO_EVENT_CALLBACK callback,
    FMOD_STUDIO_EVENT_CALLBACK_TYPE callbackmask) {
    UNUSED(eventinstance, callback, callbackmask);
    return Reject("FMOD_Studio_EventInstance_SetCallback", "native callback");
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_GetUserData(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, void **userdata) {
    return StudioGetUserData(eventinstance, userdata);
}

FMOD_RESULT F_API FMOD_Studio_EventInstance_SetUserData(
    FMOD_STUDIO_EVENTINSTANCE *eventinstance, void *userdata) {
    return StudioSetUserData(eventinstance, userdata);
}

/* ------------------------------------------------------------------ */
/* Studio Bus & VCA                                                   */
/* ------------------------------------------------------------------ */

FMOD_BOOL F_API FMOD_Studio_Bus_IsValid(FMOD_STUDIO_BUS *bus) {
    return StudioIsValid(wire::Studio_Bus_IsValid, bus);
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetID(FMOD_STUDIO_BUS *bus, FMOD_GUID *id) {
    return StudioGetID(wire::Studio_Bus_GetID, bus, id);
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetPath(FMOD_STUDIO_BUS *bus, char *path,
                                          int size, int *retrieved) {
    return StudioGetPath(wire::Studio_Bus_GetPath, bus, path, size, retrieved);
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetVolume(FMOD_STUDIO_BUS *bus, float *volume,
                                            float *finalvolume) {
    return StudioGet2<float>(wire::Studio_Bus_GetVolume, bus, volume, finalvolume);
}

FMOD_RESULT F_API FMOD_Studio_Bus_SetVolume(FMOD_STUDIO_BUS *bus, float volume) {
    return StudioSet1<float>(wire::Studio_Bus_SetVolume, bus, volume);
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetPaused(FMOD_STUDIO_BUS *bus,
                                            FMOD_BOOL *paused) {
    return StudioGet1<int32_t>(wire::Studio_Bus_GetPaused, bus, paused);
}

FMOD_RESULT F_API FMOD_Studio_Bus_SetPaused(FMOD_STUDIO_BUS *bus,
                                            FMOD_BOOL paused) {
    return StudioSet1<int32_t>(wire::Studio_Bus_SetPaused, bus, paused);
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetMute(FMOD_STUDIO_BUS *bus,
                                          FMOD_BOOL *mute) {
    return StudioGet1<int32_t>(wire::Studio_Bus_GetMute, bus, mute);
}

FMOD_RESULT F_API FMOD_Studio_Bus_SetMute(FMOD_STUDIO_BUS *bus, FMOD_BOOL mute) {
    return StudioSet1<int32_t>(wire::Studio_Bus_SetMute, bus, mute);
}

FMOD_RESULT F_API FMOD_Studio_Bus_StopAllEvents(FMOD_STUDIO_BUS *bus,
                                                FMOD_STUDIO_STOP_MODE mode) {
    return StudioSet1<int32_t>(wire::Studio_Bus_StopAllEvents,
                               bus, ToWireStopMode(mode));
}

#if FMOD_VERSION >= 0x00020000
FMOD_RESULT F_API FMOD_Studio_Bus_GetPortIndex(FMOD_STUDIO_BUS *bus,
                                               FMOD_PORT_INDEX *index) {
    auto h = RequireHandle(bus);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (index) *index = 0;
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_Bus_SetPortIndex(FMOD_STUDIO_BUS *bus,
                                               FMOD_PORT_INDEX index) {
    auto h = RequireHandle(bus);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    UNUSED(index);
    return Reject("FMOD_Studio_Bus_SetPortIndex", "output ports");
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetCPUUsage(FMOD_STUDIO_BUS *bus,
                                              unsigned int *exclusive,
                                              unsigned int *inclusive) {
    auto h = RequireHandle(bus);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (exclusive) *exclusive = 0;
    if (inclusive) *inclusive = 0;
    return FMOD_OK;
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetMemoryUsage(
    FMOD_STUDIO_BUS *bus, FMOD_STUDIO_MEMORY_USAGE *memoryusage) {
    UNUSED(bus, memoryusage);
    return Reject("FMOD_Studio_Bus_GetMemoryUsage", "memory usage");
}
#endif

FMOD_RESULT F_API FMOD_Studio_Bus_LockChannelGroup(FMOD_STUDIO_BUS *bus) {
    return StudioCall0(wire::Studio_Bus_LockChannelGroup, bus);
}

FMOD_RESULT F_API FMOD_Studio_Bus_UnlockChannelGroup(FMOD_STUDIO_BUS *bus) {
    return StudioCall0(wire::Studio_Bus_UnlockChannelGroup, bus);
}

FMOD_RESULT F_API FMOD_Studio_Bus_GetChannelGroup(FMOD_STUDIO_BUS *bus,
                                                  FMOD_CHANNELGROUP **group) {
    return StudioGetHandle(wire::Studio_Bus_GetChannelGroup, bus, group);
}

/* Bus userdata entry points for FMOD 1.10 managed bindings */
FAUX_PUBLIC FMOD_RESULT FMOD_Studio_Bus_GetUserData(FMOD_STUDIO_BUS *bus,
                                                    void **userdata) {
    auto h = RequireHandle(bus);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    if (userdata) *userdata = AuxUserDataGet(h);
    return FMOD_OK;
}

FAUX_PUBLIC FMOD_RESULT FMOD_Studio_Bus_SetUserData(FMOD_STUDIO_BUS *bus,
                                                    void *userdata) {
    auto h = RequireHandle(bus);
    if (!h) return FMOD_ERR_INVALID_HANDLE;
    AuxUserDataSet(h, userdata);
    return FMOD_OK;
}

FMOD_BOOL F_API FMOD_Studio_VCA_IsValid(FMOD_STUDIO_VCA *vca) {
    return StudioIsValid(wire::Studio_VCA_IsValid, vca);
}

FMOD_RESULT F_API FMOD_Studio_VCA_GetID(FMOD_STUDIO_VCA *vca, FMOD_GUID *id) {
    return StudioGetID(wire::Studio_VCA_GetID, vca, id);
}

FMOD_RESULT F_API FMOD_Studio_VCA_GetPath(FMOD_STUDIO_VCA *vca, char *path,
                                          int size, int *retrieved) {
    return StudioGetPath(wire::Studio_VCA_GetPath, vca, path, size, retrieved);
}

FMOD_RESULT F_API FMOD_Studio_VCA_GetVolume(FMOD_STUDIO_VCA *vca, float *volume,
                                            float *finalvolume) {
    return StudioGet2<float>(wire::Studio_VCA_GetVolume, vca, volume, finalvolume);
}

FMOD_RESULT F_API FMOD_Studio_VCA_SetVolume(FMOD_STUDIO_VCA *vca, float volume) {
    return StudioSet1<float>(wire::Studio_VCA_SetVolume, vca, volume);
}

/* ------------------------------------------------------------------ */
/* Studio CommandReplay (unsupported)                                 */
/* ------------------------------------------------------------------ */

FMOD_BOOL F_API FMOD_Studio_CommandReplay_IsValid(
    FMOD_STUDIO_COMMANDREPLAY *replay) {
    UNUSED(replay);
    return 0;
}

#define FAUX_REPLAY_REJECT(name, ...) \
    FMOD_RESULT F_API name(FMOD_STUDIO_COMMANDREPLAY *__VA_OPT__(,) __VA_ARGS__) { \
        return Reject(#name, "command replay is diagnostic only"); \
    }

FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetSystem, FMOD_STUDIO_SYSTEM **)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetLength, float *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetCommandCount, int *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetCommandInfo, int, FMOD_STUDIO_COMMAND_INFO *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetCommandString, int, char *, int)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetCommandAtTime, float, int *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SetBankPath, const char *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_Start)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_Stop)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SeekToTime, float)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SeekToCommand, int)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetPaused, FMOD_BOOL *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SetPaused, FMOD_BOOL)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetPlaybackState, FMOD_STUDIO_PLAYBACK_STATE *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetCurrentCommand, int *, float *)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_Release)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SetFrameCallback, FMOD_STUDIO_COMMANDREPLAY_FRAME_CALLBACK)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SetLoadBankCallback, FMOD_STUDIO_COMMANDREPLAY_LOAD_BANK_CALLBACK)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SetCreateInstanceCallback, FMOD_STUDIO_COMMANDREPLAY_CREATE_INSTANCE_CALLBACK)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_GetUserData, void **)
FAUX_REPLAY_REJECT(FMOD_Studio_CommandReplay_SetUserData, void *)

#undef FAUX_REPLAY_REJECT

} // extern "C"

/* ------------------------------------------------------------------ */
/* Complete C++ FMOD::Studio::* Class Method Forwarding               */
/* ------------------------------------------------------------------ */

namespace FMOD {
namespace Studio {

#define STUDIO_FWD_M(Cls, meth, CMethod, arity) \
    FAUX_CPP_FWD_M(Cls, meth, FMOD_Studio_##Cls##_##CMethod, arity)
#define STUDIO_FWD_C(Cls, meth, CMethod, arity) \
    FAUX_CPP_FWD_C(Cls, meth, FMOD_Studio_##Cls##_##CMethod, arity)
#define STUDIO_FWD_S(Cls, meth, CMethod, arity) \
    FAUX_CPP_FWD_S(Cls, meth, FMOD_Studio_##Cls##_##CMethod, arity)

/* System */
STUDIO_FWD_S(System, create,                        Create,                        2)
STUDIO_FWD_M(System, setAdvancedSettings,           SetAdvancedSettings,           1)
STUDIO_FWD_M(System, getAdvancedSettings,           GetAdvancedSettings,           1)
STUDIO_FWD_M(System, initialize,                    Initialize,                    4)
STUDIO_FWD_M(System, release,                       Release,                       0)
STUDIO_FWD_C(System, isValid,                       IsValid,                       0)
STUDIO_FWD_M(System, update,                        Update,                        0)
STUDIO_FWD_M(System, flushCommands,                 FlushCommands,                 0)
STUDIO_FWD_M(System, flushSampleLoading,            FlushSampleLoading,            0)
#if FMOD_VERSION >= 0x00020000
STUDIO_FWD_C(System, getCoreSystem,                 GetCoreSystem,                 1)
#else
STUDIO_FWD_C(System, getLowLevelSystem,             GetLowLevelSystem,             1)
#endif
STUDIO_FWD_C(System, getEvent,                      GetEvent,                      2)
STUDIO_FWD_C(System, getBus,                        GetBus,                        2)
STUDIO_FWD_C(System, getVCA,                        GetVCA,                        2)
STUDIO_FWD_C(System, getBank,                       GetBank,                       2)
STUDIO_FWD_C(System, getEventByID,                  GetEventByID,                  2)
STUDIO_FWD_C(System, getBusByID,                    GetBusByID,                    2)
STUDIO_FWD_C(System, getVCAByID,                    GetVCAByID,                    2)
STUDIO_FWD_C(System, getBankByID,                   GetBankByID,                   2)
STUDIO_FWD_C(System, getSoundInfo,                  GetSoundInfo,                  2)
STUDIO_FWD_C(System, lookupID,                      LookupID,                      2)
STUDIO_FWD_C(System, lookupPath,                    LookupPath,                    4)
STUDIO_FWD_M(System, getNumListeners,               GetNumListeners,               1)
STUDIO_FWD_M(System, setNumListeners,               SetNumListeners,               1)
#if FMOD_VERSION >= 0x00020000
STUDIO_FWD_C(System, getListenerAttributes,         GetListenerAttributes,         3)
STUDIO_FWD_M(System, setListenerAttributes,         SetListenerAttributes,         3)
STUDIO_FWD_C(System, getParameterDescriptionByName, GetParameterDescriptionByName, 2)
STUDIO_FWD_C(System, getParameterDescriptionByID,   GetParameterDescriptionByID,   2)
STUDIO_FWD_C(System, getParameterLabelByName,       GetParameterLabelByName,       5)
STUDIO_FWD_C(System, getParameterLabelByID,         GetParameterLabelByID,         5)
STUDIO_FWD_C(System, getParameterByID,              GetParameterByID,              3)
STUDIO_FWD_M(System, setParameterByID,              SetParameterByID,              3)
STUDIO_FWD_M(System, setParameterByIDWithLabel,     SetParameterByIDWithLabel,     3)
STUDIO_FWD_M(System, setParametersByIDs,            SetParametersByIDs,            4)
STUDIO_FWD_C(System, getParameterByName,            GetParameterByName,            3)
STUDIO_FWD_M(System, setParameterByName,            SetParameterByName,            3)
STUDIO_FWD_M(System, setParameterByNameWithLabel,   SetParameterByNameWithLabel,   3)
STUDIO_FWD_C(System, getParameterDescriptionCount,  GetParameterDescriptionCount,  1)
STUDIO_FWD_C(System, getParameterDescriptionList,   GetParameterDescriptionList,   3)
STUDIO_FWD_C(System, getCPUUsage,                   GetCPUUsage,                   2)
STUDIO_FWD_C(System, getMemoryUsage,                GetMemoryUsage,                1)
#else
STUDIO_FWD_C(System, getListenerAttributes,         GetListenerAttributes,         2)
STUDIO_FWD_M(System, setListenerAttributes,         SetListenerAttributes,         2)
STUDIO_FWD_C(System, getCPUUsage,                   GetCPUUsage,                   1)
#endif
STUDIO_FWD_M(System, getListenerWeight,             GetListenerWeight,             2)
STUDIO_FWD_M(System, setListenerWeight,             SetListenerWeight,             2)
STUDIO_FWD_M(System, loadBankFile,                  LoadBankFile,                  3)
STUDIO_FWD_M(System, loadBankMemory,                LoadBankMemory,                5)
STUDIO_FWD_M(System, loadBankCustom,                LoadBankCustom,                3)
STUDIO_FWD_M(System, unloadAll,                     UnloadAll,                     0)
STUDIO_FWD_C(System, getBufferUsage,                GetBufferUsage,                1)
STUDIO_FWD_M(System, resetBufferUsage,              ResetBufferUsage,              0)
STUDIO_FWD_M(System, registerPlugin,                RegisterPlugin,                1)
STUDIO_FWD_M(System, unregisterPlugin,              UnregisterPlugin,              1)
STUDIO_FWD_C(System, getBankCount,                  GetBankCount,                  1)
STUDIO_FWD_C(System, getBankList,                   GetBankList,                   3)
STUDIO_FWD_M(System, startCommandCapture,           StartCommandCapture,           2)
STUDIO_FWD_M(System, stopCommandCapture,            StopCommandCapture,            0)
STUDIO_FWD_M(System, loadCommandReplay,             LoadCommandReplay,             3)
STUDIO_FWD_M(System, setCallback,                   SetCallback,                   2)
STUDIO_FWD_C(System, getUserData,                   GetUserData,                   1)
STUDIO_FWD_M(System, setUserData,                   SetUserData,                   1)

/* EventDescription */
STUDIO_FWD_C(EventDescription, isValid,                        IsValid,                        0)
STUDIO_FWD_C(EventDescription, getID,                          GetID,                          1)
STUDIO_FWD_C(EventDescription, getPath,                        GetPath,                        3)
#if FMOD_VERSION >= 0x00020000
STUDIO_FWD_C(EventDescription, getParameterDescriptionCount,   GetParameterDescriptionCount,   1)
STUDIO_FWD_C(EventDescription, getParameterDescriptionByIndex, GetParameterDescriptionByIndex, 2)
STUDIO_FWD_C(EventDescription, getParameterDescriptionByName,  GetParameterDescriptionByName,  2)
STUDIO_FWD_C(EventDescription, getParameterDescriptionByID,    GetParameterDescriptionByID,    2)
STUDIO_FWD_C(EventDescription, getParameterLabelByIndex,       GetParameterLabelByIndex,       5)
STUDIO_FWD_C(EventDescription, getParameterLabelByName,        GetParameterLabelByName,        5)
STUDIO_FWD_C(EventDescription, getParameterLabelByID,          GetParameterLabelByID,          5)
#if FMOD_VERSION >= 0x00020400
STUDIO_FWD_C(EventDescription, getMinMaxDistance,              GetMinMaxDistance,              3)
#else
STUDIO_FWD_C(EventDescription, getMinMaxDistance,              GetMinMaxDistance,              2)
#endif
STUDIO_FWD_C(EventDescription, isDopplerEnabled,               IsDopplerEnabled,               1)
STUDIO_FWD_C(EventDescription, hasSustainPoint,                HasSustainPoint,                1)
#else
STUDIO_FWD_C(EventDescription, getParameterCount,              GetParameterCount,              1)
STUDIO_FWD_C(EventDescription, getParameterByIndex,            GetParameterByIndex,            2)
STUDIO_FWD_C(EventDescription, getParameter,                   GetParameter,                   2)
STUDIO_FWD_C(EventDescription, getMinimumDistance,             GetMinimumDistance,             1)
STUDIO_FWD_C(EventDescription, getMaximumDistance,             GetMaximumDistance,             1)
STUDIO_FWD_C(EventDescription, hasCue,                         HasCue,                         1)
#endif
STUDIO_FWD_C(EventDescription, getUserPropertyCount,           GetUserPropertyCount,           1)
STUDIO_FWD_C(EventDescription, getUserPropertyByIndex,         GetUserPropertyByIndex,         2)
STUDIO_FWD_C(EventDescription, getUserProperty,                GetUserProperty,                2)
STUDIO_FWD_C(EventDescription, getLength,                      GetLength,                      1)
STUDIO_FWD_C(EventDescription, getSoundSize,                   GetSoundSize,                   1)
STUDIO_FWD_C(EventDescription, isSnapshot,                     IsSnapshot,                     1)
STUDIO_FWD_C(EventDescription, isOneshot,                      IsOneshot,                      1)
STUDIO_FWD_C(EventDescription, isStream,                       IsStream,                       1)
STUDIO_FWD_C(EventDescription, is3D,                           Is3D,                           1)
STUDIO_FWD_C(EventDescription, createInstance,                 CreateInstance,                 1)
STUDIO_FWD_C(EventDescription, getInstanceCount,               GetInstanceCount,               1)
STUDIO_FWD_C(EventDescription, getInstanceList,                GetInstanceList,                3)
STUDIO_FWD_M(EventDescription, loadSampleData,                 LoadSampleData,                 0)
STUDIO_FWD_M(EventDescription, unloadSampleData,               UnloadSampleData,               0)
STUDIO_FWD_C(EventDescription, getSampleLoadingState,          GetSampleLoadingState,          1)
STUDIO_FWD_M(EventDescription, releaseAllInstances,            ReleaseAllInstances,            0)
STUDIO_FWD_M(EventDescription, setCallback,                    SetCallback,                    2)
STUDIO_FWD_C(EventDescription, getUserData,                    GetUserData,                    1)
STUDIO_FWD_M(EventDescription, setUserData,                    SetUserData,                    1)

/* EventInstance */
STUDIO_FWD_C(EventInstance, isValid,                     IsValid,                     0)
STUDIO_FWD_C(EventInstance, getDescription,              GetDescription,              1)
#if FMOD_VERSION >= 0x00020300
STUDIO_FWD_C(EventInstance, getSystem,                   GetSystem,                   1)
#endif
STUDIO_FWD_C(EventInstance, getVolume,                   GetVolume,                   2)
STUDIO_FWD_M(EventInstance, setVolume,                   SetVolume,                   1)
STUDIO_FWD_C(EventInstance, getPitch,                    GetPitch,                    2)
STUDIO_FWD_M(EventInstance, setPitch,                    SetPitch,                    1)
STUDIO_FWD_C(EventInstance, get3DAttributes,             Get3DAttributes,             1)
STUDIO_FWD_M(EventInstance, set3DAttributes,             Set3DAttributes,             1)
STUDIO_FWD_C(EventInstance, getListenerMask,             GetListenerMask,             1)
STUDIO_FWD_M(EventInstance, setListenerMask,             SetListenerMask,             1)
STUDIO_FWD_C(EventInstance, getProperty,                 GetProperty,                 2)
STUDIO_FWD_M(EventInstance, setProperty,                 SetProperty,                 2)
STUDIO_FWD_C(EventInstance, getReverbLevel,              GetReverbLevel,              2)
STUDIO_FWD_M(EventInstance, setReverbLevel,              SetReverbLevel,              2)
STUDIO_FWD_C(EventInstance, getPaused,                   GetPaused,                   1)
STUDIO_FWD_M(EventInstance, setPaused,                   SetPaused,                   1)
STUDIO_FWD_M(EventInstance, start,                       Start,                       0)
STUDIO_FWD_M(EventInstance, stop,                        Stop,                        1)
STUDIO_FWD_C(EventInstance, getTimelinePosition,         GetTimelinePosition,         1)
STUDIO_FWD_M(EventInstance, setTimelinePosition,         SetTimelinePosition,         1)
STUDIO_FWD_C(EventInstance, getPlaybackState,            GetPlaybackState,            1)
STUDIO_FWD_C(EventInstance, getChannelGroup,             GetChannelGroup,             1)
STUDIO_FWD_M(EventInstance, release,                     Release,                     0)
STUDIO_FWD_C(EventInstance, isVirtual,                   IsVirtual,                   1)
#if FMOD_VERSION >= 0x00020000
STUDIO_FWD_C(EventInstance, getMinMaxDistance,           GetMinMaxDistance,           2)
STUDIO_FWD_C(EventInstance, getParameterByID,            GetParameterByID,            3)
STUDIO_FWD_M(EventInstance, setParameterByID,            SetParameterByID,            3)
STUDIO_FWD_M(EventInstance, setParameterByIDWithLabel,   SetParameterByIDWithLabel,   3)
STUDIO_FWD_M(EventInstance, setParametersByIDs,          SetParametersByIDs,          4)
STUDIO_FWD_C(EventInstance, getParameterByName,          GetParameterByName,          3)
STUDIO_FWD_M(EventInstance, setParameterByName,          SetParameterByName,          3)
STUDIO_FWD_M(EventInstance, setParameterByNameWithLabel, SetParameterByNameWithLabel, 3)
STUDIO_FWD_M(EventInstance, keyOff,                      KeyOff,                      0)
#if FMOD_VERSION >= 0x00020400
STUDIO_FWD_M(EventInstance, addAudioTableKey,            AddAudioTableKey,            1)
STUDIO_FWD_M(EventInstance, clearAudioTableKeys,         ClearAudioTableKeys,         0)
#endif
STUDIO_FWD_C(EventInstance, getCPUUsage,                 GetCPUUsage,                 2)
STUDIO_FWD_C(EventInstance, getMemoryUsage,              GetMemoryUsage,              1)
#else
STUDIO_FWD_M(EventInstance, getParameterValue,           GetParameterValue,           3)
STUDIO_FWD_M(EventInstance, setParameterValue,           SetParameterValue,           2)
STUDIO_FWD_M(EventInstance, getParameterValueByIndex,    GetParameterValueByIndex,    3)
STUDIO_FWD_M(EventInstance, setParameterValueByIndex,    SetParameterValueByIndex,    2)
STUDIO_FWD_M(EventInstance, setParameterValuesByIndices, SetParameterValuesByIndices, 3)
STUDIO_FWD_C(EventInstance, getParameter,                GetParameter,                2)
STUDIO_FWD_C(EventInstance, getParameterByIndex,         GetParameterByIndex,         2)
STUDIO_FWD_C(EventInstance, getParameterCount,           GetParameterCount,           1)
STUDIO_FWD_M(EventInstance, triggerCue,                  TriggerCue,                  0)

/* ParameterInstance (1.10) */
STUDIO_FWD_C(ParameterInstance, isValid,        IsValid,        0)
STUDIO_FWD_C(ParameterInstance, getDescription, GetDescription, 1)
STUDIO_FWD_C(ParameterInstance, getValue,       GetValue,       1)
STUDIO_FWD_M(ParameterInstance, setValue,       SetValue,       1)
#endif
STUDIO_FWD_M(EventInstance, setCallback,                 SetCallback,                 2)
STUDIO_FWD_C(EventInstance, getUserData,                 GetUserData,                 1)
STUDIO_FWD_M(EventInstance, setUserData,                 SetUserData,                 1)

/* Bus */
STUDIO_FWD_C(Bus, isValid,            IsValid,            0)
STUDIO_FWD_C(Bus, getID,              GetID,              1)
STUDIO_FWD_C(Bus, getPath,            GetPath,            3)
STUDIO_FWD_C(Bus, getVolume,          GetVolume,          2)
STUDIO_FWD_M(Bus, setVolume,          SetVolume,          1)
STUDIO_FWD_C(Bus, getPaused,          GetPaused,          1)
STUDIO_FWD_M(Bus, setPaused,          SetPaused,          1)
STUDIO_FWD_C(Bus, getMute,            GetMute,            1)
STUDIO_FWD_M(Bus, setMute,            SetMute,            1)
STUDIO_FWD_M(Bus, stopAllEvents,      StopAllEvents,      1)
#if FMOD_VERSION >= 0x00020000
STUDIO_FWD_C(Bus, getPortIndex,       GetPortIndex,       1)
STUDIO_FWD_M(Bus, setPortIndex,       SetPortIndex,       1)
STUDIO_FWD_C(Bus, getCPUUsage,        GetCPUUsage,        2)
STUDIO_FWD_C(Bus, getMemoryUsage,     GetMemoryUsage,     1)
#endif
STUDIO_FWD_M(Bus, lockChannelGroup,   LockChannelGroup,   0)
STUDIO_FWD_M(Bus, unlockChannelGroup, UnlockChannelGroup, 0)
STUDIO_FWD_C(Bus, getChannelGroup,    GetChannelGroup,    1)

/* VCA */
STUDIO_FWD_C(VCA, isValid,   IsValid,   0)
STUDIO_FWD_C(VCA, getID,     GetID,     1)
STUDIO_FWD_C(VCA, getPath,   GetPath,   3)
STUDIO_FWD_C(VCA, getVolume, GetVolume, 2)
STUDIO_FWD_M(VCA, setVolume, SetVolume, 1)

/* Bank */
STUDIO_FWD_C(Bank, isValid,               IsValid,               0)
STUDIO_FWD_C(Bank, getID,                 GetID,                 1)
STUDIO_FWD_C(Bank, getPath,               GetPath,               3)
STUDIO_FWD_M(Bank, unload,                Unload,                0)
STUDIO_FWD_M(Bank, loadSampleData,        LoadSampleData,        0)
STUDIO_FWD_M(Bank, unloadSampleData,      UnloadSampleData,      0)
STUDIO_FWD_C(Bank, getLoadingState,       GetLoadingState,       1)
STUDIO_FWD_C(Bank, getSampleLoadingState, GetSampleLoadingState, 1)
STUDIO_FWD_C(Bank, getStringCount,        GetStringCount,        1)
STUDIO_FWD_C(Bank, getStringInfo,         GetStringInfo,         5)
STUDIO_FWD_C(Bank, getEventCount,         GetEventCount,         1)
STUDIO_FWD_C(Bank, getEventList,          GetEventList,          3)
STUDIO_FWD_C(Bank, getBusCount,           GetBusCount,           1)
STUDIO_FWD_C(Bank, getBusList,            GetBusList,            3)
STUDIO_FWD_C(Bank, getVCACount,           GetVCACount,           1)
STUDIO_FWD_C(Bank, getVCAList,            GetVCAList,            3)
STUDIO_FWD_C(Bank, getUserData,           GetUserData,           1)
STUDIO_FWD_M(Bank, setUserData,           SetUserData,           1)

/* CommandReplay */
STUDIO_FWD_C(CommandReplay, isValid,                   IsValid,                   0)
STUDIO_FWD_C(CommandReplay, getSystem,                 GetSystem,                 1)
STUDIO_FWD_C(CommandReplay, getLength,                 GetLength,                 1)
STUDIO_FWD_C(CommandReplay, getCommandCount,           GetCommandCount,           1)
STUDIO_FWD_C(CommandReplay, getCommandInfo,            GetCommandInfo,            2)
STUDIO_FWD_C(CommandReplay, getCommandString,          GetCommandString,          3)
STUDIO_FWD_C(CommandReplay, getCommandAtTime,          GetCommandAtTime,          2)
STUDIO_FWD_M(CommandReplay, setBankPath,               SetBankPath,               1)
STUDIO_FWD_M(CommandReplay, start,                     Start,                     0)
STUDIO_FWD_M(CommandReplay, stop,                      Stop,                      0)
STUDIO_FWD_M(CommandReplay, seekToTime,                SeekToTime,                1)
STUDIO_FWD_M(CommandReplay, seekToCommand,             SeekToCommand,             1)
STUDIO_FWD_C(CommandReplay, getPaused,                 GetPaused,                 1)
STUDIO_FWD_M(CommandReplay, setPaused,                 SetPaused,                 1)
STUDIO_FWD_C(CommandReplay, getPlaybackState,          GetPlaybackState,          1)
STUDIO_FWD_C(CommandReplay, getCurrentCommand,         GetCurrentCommand,         2)
STUDIO_FWD_M(CommandReplay, release,                   Release,                   0)
STUDIO_FWD_M(CommandReplay, setFrameCallback,          SetFrameCallback,          1)
STUDIO_FWD_M(CommandReplay, setLoadBankCallback,       SetLoadBankCallback,       1)
STUDIO_FWD_M(CommandReplay, setCreateInstanceCallback, SetCreateInstanceCallback, 1)
STUDIO_FWD_C(CommandReplay, getUserData,               GetUserData,               1)
STUDIO_FWD_M(CommandReplay, setUserData,               SetUserData,               1)

#undef STUDIO_FWD_M
#undef STUDIO_FWD_C
#undef STUDIO_FWD_S

} // namespace Studio
} // namespace FMOD

/* ------------------------------------------------------------------ */
/* Studio Symbol Lookup Table                                         */
/* ------------------------------------------------------------------ */

#define FAUX_STUDIO_COMMON_EXPORTS(X)                                           \
    X(FMOD_Studio_ParseID)                                                      \
    X(FMOD_Studio_System_Create) X(FMOD_Studio_System_Release)                  \
    X(FMOD_Studio_System_IsValid)                                               \
    X(FMOD_Studio_System_Initialize) X(FMOD_Studio_System_Update)               \
    X(FMOD_Studio_System_GetEvent) X(FMOD_Studio_System_GetEventByID)           \
    X(FMOD_Studio_System_GetBus) X(FMOD_Studio_System_GetVCA)                   \
    X(FMOD_Studio_System_GetBank) X(FMOD_Studio_System_GetBusByID)              \
    X(FMOD_Studio_System_GetVCAByID) X(FMOD_Studio_System_GetBankByID)          \
    X(FMOD_Studio_System_GetBankCount) X(FMOD_Studio_System_GetBankList)        \
    X(FMOD_Studio_System_LookupID) X(FMOD_Studio_System_LookupPath)             \
    X(FMOD_Studio_System_LoadBankFile) X(FMOD_Studio_System_LoadBankMemory)     \
    X(FMOD_Studio_System_UnloadAll) X(FMOD_Studio_System_FlushCommands)         \
    X(FMOD_Studio_System_FlushSampleLoading)                                    \
    X(FMOD_Studio_System_GetNumListeners) X(FMOD_Studio_System_SetNumListeners) \
    X(FMOD_Studio_System_GetListenerAttributes)                                 \
    X(FMOD_Studio_System_SetListenerAttributes)                                 \
    X(FMOD_Studio_System_GetListenerWeight)                                     \
    X(FMOD_Studio_System_SetListenerWeight)                                     \
    X(FMOD_Studio_System_GetCPUUsage) X(FMOD_Studio_System_GetBufferUsage)      \
    X(FMOD_Studio_System_ResetBufferUsage)                                      \
    X(FMOD_Studio_System_SetUserData) X(FMOD_Studio_System_GetUserData)         \
    X(FMOD_Studio_System_SetCallback) X(FMOD_Studio_System_RegisterPlugin)      \
    X(FMOD_Studio_System_UnregisterPlugin)                                      \
    X(FMOD_Studio_System_GetAdvancedSettings)                                   \
    X(FMOD_Studio_System_SetAdvancedSettings)                                   \
    X(FMOD_Studio_System_LoadBankCustom) X(FMOD_Studio_System_GetSoundInfo)     \
    X(FMOD_Studio_System_StartCommandCapture)                                   \
    X(FMOD_Studio_System_StopCommandCapture)                                    \
    X(FMOD_Studio_System_LoadCommandReplay)                                     \
    X(FMOD_Studio_Bank_IsValid) X(FMOD_Studio_Bank_GetID)                       \
    X(FMOD_Studio_Bank_GetPath) X(FMOD_Studio_Bank_Unload)                      \
    X(FMOD_Studio_Bank_LoadSampleData) X(FMOD_Studio_Bank_UnloadSampleData)     \
    X(FMOD_Studio_Bank_GetLoadingState)                                         \
    X(FMOD_Studio_Bank_GetSampleLoadingState)                                   \
    X(FMOD_Studio_Bank_GetStringCount) X(FMOD_Studio_Bank_GetStringInfo)        \
    X(FMOD_Studio_Bank_GetEventCount) X(FMOD_Studio_Bank_GetEventList)          \
    X(FMOD_Studio_Bank_GetBusCount) X(FMOD_Studio_Bank_GetBusList)              \
    X(FMOD_Studio_Bank_GetVCACount) X(FMOD_Studio_Bank_GetVCAList)              \
    X(FMOD_Studio_Bank_GetUserData) X(FMOD_Studio_Bank_SetUserData)             \
    X(FMOD_Studio_EventDescription_IsValid)                                     \
    X(FMOD_Studio_EventDescription_GetID)                                       \
    X(FMOD_Studio_EventDescription_GetPath)                                     \
    X(FMOD_Studio_EventDescription_GetLength)                                   \
    X(FMOD_Studio_EventDescription_GetSoundSize)                                \
    X(FMOD_Studio_EventDescription_IsSnapshot)                                  \
    X(FMOD_Studio_EventDescription_IsOneshot)                                   \
    X(FMOD_Studio_EventDescription_IsStream)                                    \
    X(FMOD_Studio_EventDescription_Is3D)                                        \
    X(FMOD_Studio_EventDescription_CreateInstance)                              \
    X(FMOD_Studio_EventDescription_GetInstanceCount)                            \
    X(FMOD_Studio_EventDescription_GetInstanceList)                             \
    X(FMOD_Studio_EventDescription_LoadSampleData)                              \
    X(FMOD_Studio_EventDescription_UnloadSampleData)                            \
    X(FMOD_Studio_EventDescription_GetSampleLoadingState)                       \
    X(FMOD_Studio_EventDescription_ReleaseAllInstances)                         \
    X(FMOD_Studio_EventDescription_SetCallback)                                 \
    X(FMOD_Studio_EventDescription_GetUserData)                                 \
    X(FMOD_Studio_EventDescription_SetUserData)                                 \
    X(FMOD_Studio_EventDescription_GetUserPropertyCount)                        \
    X(FMOD_Studio_EventDescription_GetUserPropertyByIndex)                      \
    X(FMOD_Studio_EventDescription_GetUserProperty)                             \
    X(FMOD_Studio_EventInstance_IsValid)                                        \
    X(FMOD_Studio_EventInstance_GetDescription)                                 \
    X(FMOD_Studio_EventInstance_GetVolume)                                      \
    X(FMOD_Studio_EventInstance_SetVolume)                                      \
    X(FMOD_Studio_EventInstance_GetPitch) X(FMOD_Studio_EventInstance_SetPitch) \
    X(FMOD_Studio_EventInstance_Get3DAttributes)                                \
    X(FMOD_Studio_EventInstance_Set3DAttributes)                                \
    X(FMOD_Studio_EventInstance_GetListenerMask)                                \
    X(FMOD_Studio_EventInstance_SetListenerMask)                                \
    X(FMOD_Studio_EventInstance_GetProperty)                                    \
    X(FMOD_Studio_EventInstance_SetProperty)                                    \
    X(FMOD_Studio_EventInstance_GetReverbLevel)                                 \
    X(FMOD_Studio_EventInstance_SetReverbLevel)                                 \
    X(FMOD_Studio_EventInstance_GetPaused)                                      \
    X(FMOD_Studio_EventInstance_SetPaused)                                      \
    X(FMOD_Studio_EventInstance_Start) X(FMOD_Studio_EventInstance_Stop)        \
    X(FMOD_Studio_EventInstance_GetTimelinePosition)                            \
    X(FMOD_Studio_EventInstance_SetTimelinePosition)                            \
    X(FMOD_Studio_EventInstance_GetPlaybackState)                               \
    X(FMOD_Studio_EventInstance_GetChannelGroup)                                \
    X(FMOD_Studio_EventInstance_Release)                                        \
    X(FMOD_Studio_EventInstance_IsVirtual)                                      \
    X(FMOD_Studio_EventInstance_SetCallback)                                    \
    X(FMOD_Studio_EventInstance_GetUserData)                                    \
    X(FMOD_Studio_EventInstance_SetUserData)                                    \
    X(FMOD_Studio_Bus_IsValid) X(FMOD_Studio_Bus_GetID)                         \
    X(FMOD_Studio_Bus_GetPath) X(FMOD_Studio_Bus_GetVolume)                     \
    X(FMOD_Studio_Bus_SetVolume) X(FMOD_Studio_Bus_GetPaused)                   \
    X(FMOD_Studio_Bus_SetPaused) X(FMOD_Studio_Bus_GetMute)                     \
    X(FMOD_Studio_Bus_SetMute) X(FMOD_Studio_Bus_StopAllEvents)                 \
    X(FMOD_Studio_Bus_LockChannelGroup) X(FMOD_Studio_Bus_UnlockChannelGroup)   \
    X(FMOD_Studio_Bus_GetChannelGroup) X(FMOD_Studio_Bus_GetUserData)           \
    X(FMOD_Studio_Bus_SetUserData)                                              \
    X(FMOD_Studio_VCA_IsValid) X(FMOD_Studio_VCA_GetID)                         \
    X(FMOD_Studio_VCA_GetPath) X(FMOD_Studio_VCA_GetVolume)                     \
    X(FMOD_Studio_VCA_SetVolume)                                                \
    X(FMOD_Studio_CommandReplay_IsValid)                                        \
    X(FMOD_Studio_CommandReplay_GetSystem)                                      \
    X(FMOD_Studio_CommandReplay_GetLength)                                      \
    X(FMOD_Studio_CommandReplay_GetCommandCount)                                \
    X(FMOD_Studio_CommandReplay_GetCommandInfo)                                 \
    X(FMOD_Studio_CommandReplay_GetCommandString)                               \
    X(FMOD_Studio_CommandReplay_GetCommandAtTime)                               \
    X(FMOD_Studio_CommandReplay_SetBankPath)                                    \
    X(FMOD_Studio_CommandReplay_Start) X(FMOD_Studio_CommandReplay_Stop)        \
    X(FMOD_Studio_CommandReplay_SeekToTime)                                     \
    X(FMOD_Studio_CommandReplay_SeekToCommand)                                  \
    X(FMOD_Studio_CommandReplay_GetPaused)                                      \
    X(FMOD_Studio_CommandReplay_SetPaused)                                      \
    X(FMOD_Studio_CommandReplay_GetPlaybackState)                               \
    X(FMOD_Studio_CommandReplay_GetCurrentCommand)                              \
    X(FMOD_Studio_CommandReplay_Release)                                        \
    X(FMOD_Studio_CommandReplay_SetFrameCallback)                               \
    X(FMOD_Studio_CommandReplay_SetLoadBankCallback)                            \
    X(FMOD_Studio_CommandReplay_SetCreateInstanceCallback)                      \
    X(FMOD_Studio_CommandReplay_GetUserData)                                    \
    X(FMOD_Studio_CommandReplay_SetUserData)

#if FMOD_VERSION >= 0x00020000
#define FAUX_STUDIO_VER_EXPORTS(X)                                              \
    X(FMOD_Studio_System_GetCoreSystem)                                         \
    X(FMOD_Studio_System_GetParameterByName)                                    \
    X(FMOD_Studio_System_SetParameterByName)                                    \
    X(FMOD_Studio_System_SetParameterByNameWithLabel)                           \
    X(FMOD_Studio_System_GetParameterByID)                                      \
    X(FMOD_Studio_System_SetParameterByID)                                      \
    X(FMOD_Studio_System_SetParameterByIDWithLabel)                             \
    X(FMOD_Studio_System_SetParametersByIDs)                                    \
    X(FMOD_Studio_System_GetParameterDescriptionByName)                         \
    X(FMOD_Studio_System_GetParameterDescriptionByID)                           \
    X(FMOD_Studio_System_GetParameterLabelByName)                               \
    X(FMOD_Studio_System_GetParameterLabelByID)                                 \
    X(FMOD_Studio_System_GetParameterDescriptionCount)                          \
    X(FMOD_Studio_System_GetParameterDescriptionList)                           \
    X(FMOD_Studio_System_GetMemoryUsage)                                        \
    X(FMOD_Studio_EventDescription_GetParameterDescriptionCount)                \
    X(FMOD_Studio_EventDescription_GetParameterDescriptionByIndex)              \
    X(FMOD_Studio_EventDescription_GetParameterDescriptionByName)               \
    X(FMOD_Studio_EventDescription_GetParameterDescriptionByID)                 \
    X(FMOD_Studio_EventDescription_GetParameterLabelByIndex)                    \
    X(FMOD_Studio_EventDescription_GetParameterLabelByName)                     \
    X(FMOD_Studio_EventDescription_GetParameterLabelByID)                       \
    X(FMOD_Studio_EventDescription_GetMinMaxDistance)                           \
    X(FMOD_Studio_EventDescription_IsDopplerEnabled)                            \
    X(FMOD_Studio_EventDescription_HasSustainPoint)                             \
    X(FMOD_Studio_EventInstance_GetMinMaxDistance)                              \
    X(FMOD_Studio_EventInstance_GetParameterByName)                             \
    X(FMOD_Studio_EventInstance_SetParameterByName)                             \
    X(FMOD_Studio_EventInstance_SetParameterByNameWithLabel)                    \
    X(FMOD_Studio_EventInstance_GetParameterByID)                               \
    X(FMOD_Studio_EventInstance_SetParameterByID)                               \
    X(FMOD_Studio_EventInstance_SetParameterByIDWithLabel)                      \
    X(FMOD_Studio_EventInstance_SetParametersByIDs)                             \
    X(FMOD_Studio_EventInstance_KeyOff)                                         \
    X(FMOD_Studio_EventInstance_GetCPUUsage)                                    \
    X(FMOD_Studio_EventInstance_GetMemoryUsage)                                 \
    X(FMOD_Studio_Bus_GetPortIndex) X(FMOD_Studio_Bus_SetPortIndex)             \
    X(FMOD_Studio_Bus_GetCPUUsage) X(FMOD_Studio_Bus_GetMemoryUsage)
#else
#define FAUX_STUDIO_VER_EXPORTS(X)                                              \
    X(FMOD_Studio_System_GetLowLevelSystem)                                     \
    X(FMOD_Studio_EventDescription_GetParameterCount)                           \
    X(FMOD_Studio_EventDescription_GetParameterByIndex)                         \
    X(FMOD_Studio_EventDescription_GetParameter)                                \
    X(FMOD_Studio_EventDescription_GetMinimumDistance)                          \
    X(FMOD_Studio_EventDescription_GetMaximumDistance)                          \
    X(FMOD_Studio_EventDescription_HasCue)                                      \
    X(FMOD_Studio_EventInstance_GetParameter)                                   \
    X(FMOD_Studio_EventInstance_GetParameterByIndex)                            \
    X(FMOD_Studio_EventInstance_GetParameterCount)                              \
    X(FMOD_Studio_EventInstance_GetParameterValue)                              \
    X(FMOD_Studio_EventInstance_SetParameterValue)                              \
    X(FMOD_Studio_EventInstance_GetParameterValueByIndex)                       \
    X(FMOD_Studio_EventInstance_SetParameterValueByIndex)                       \
    X(FMOD_Studio_EventInstance_SetParameterValuesByIndices)                    \
    X(FMOD_Studio_EventInstance_TriggerCue)                                     \
    X(FMOD_Studio_ParameterInstance_IsValid)                                    \
    X(FMOD_Studio_ParameterInstance_GetDescription)                             \
    X(FMOD_Studio_ParameterInstance_GetValue)                                   \
    X(FMOD_Studio_ParameterInstance_SetValue)
#endif

namespace faux {

static const SymEntry g_studio_syms[] = {
#define FAUX_SYM_ENTRY(n) { #n, reinterpret_cast<void *>(n) },
    FAUX_STUDIO_COMMON_EXPORTS(FAUX_SYM_ENTRY)
    FAUX_STUDIO_VER_EXPORTS(FAUX_SYM_ENTRY)
#if FMOD_VERSION >= 0x00020300
    FAUX_SYM_ENTRY(FMOD_Studio_EventInstance_GetSystem)
#endif
#if FMOD_VERSION >= 0x00020400
    FAUX_SYM_ENTRY(FMOD_Studio_HashAudioTableKey)
    FAUX_SYM_ENTRY(FMOD_Studio_EventInstance_AddAudioTableKey)
    FAUX_SYM_ENTRY(FMOD_Studio_EventInstance_ClearAudioTableKeys)
#endif
#undef FAUX_SYM_ENTRY
};

std::span<const SymEntry> TableStudio() { return g_studio_syms; }

} // namespace faux
