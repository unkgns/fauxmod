/* wire_boundary_test.cpp - compile-time & runtime boundary guardrail checks.
 * SPDX-License-Identifier: MIT
 */
#include <fmod_studio.h>
#include <fmod_studio.hpp>
#include <stdbool.h>

#include "../src/core/core_internal.hpp"
#include "fauxmod_api.h"

#include <stdio.h>
#include <stdlib.h>

using faux::GuestHandle;
using faux::GuestPtr;
using faux::WireValue;
namespace w = faux::wire;

/* 1. Compile-time WireValue & typed wire::* contract guardrails */
static_assert(
    WireValue<int32_t> && WireValue<float> && WireValue<faux_wire_param_desc> &&
    WireValue<faux_wire_3d_attributes> && WireValue<GuestHandle<FMOD_STUDIO_BANK>>
);
static_assert(
    !WireValue<void*> && !WireValue<const char*> && !WireValue<FMOD_SYSTEM*> &&
    !WireValue<FMOD_STUDIO_PARAMETER_DESCRIPTION>
);

using HSys  = GuestHandle<FMOD_STUDIO_SYSTEM>;
using HBank = GuestHandle<FMOD_STUDIO_BANK>;
using HBus  = GuestHandle<FMOD_STUDIO_BUS>;
using HDesc = GuestHandle<FMOD_STUDIO_EVENTDESCRIPTION>;
using HInst = GuestHandle<FMOD_STUDIO_EVENTINSTANCE>;

static_assert(std::is_invocable_v<
              decltype(w::Studio_System_GetEvent),
              HSys,
              GuestPtr<char>,
              GuestPtr<HDesc>>);
static_assert(std::is_invocable_v<
              decltype(w::Studio_System_GetEvent),
              HSys,
              GuestPtr<const char>,
              GuestPtr<HDesc>>);
static_assert(!std::is_invocable_v<
              decltype(w::Studio_System_GetEvent),
              HSys,
              GuestPtr<const char>,
              GuestPtr<HBus>>);
static_assert(!std::is_invocable_v<
              decltype(w::Studio_Bank_GetPath),
              HBank,
              GuestPtr<const char>,
              int32_t,
              GuestPtr<int32_t>>);
static_assert(!std::is_invocable_v<decltype(w::Studio_Bank_Unload), HBus>);
static_assert(std::is_invocable_v<decltype(w::Studio_Bank_SetUserData), HBank, uint32_t>);
static_assert(
    !std::is_invocable_v<decltype(w::Studio_Bank_SetUserData), HInst, uint32_t>
);

int main()
{
    using namespace faux;
    int failures = 0;
    auto check   = [&](bool ok, const char* what) {
        printf("%s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) failures++;
    };

    /* 2. GuestHandle bounds & synthetic bit31 separation */
    HInst h;
    check(HInst::from_host(nullptr, h) && h.is_null(), "NULL maps to GuestHandle(0)");
    auto* valid =
        reinterpret_cast<FMOD_STUDIO_EVENTINSTANCE*>(static_cast<uintptr_t>(0x00123450u));
    check(
        HInst::from_host(valid, h) && h.raw() == 0x00123450u && h.to_host() == valid,
        "Guest offset round-trips through GuestHandle"
    );
    auto* synth =
        reinterpret_cast<FMOD_STUDIO_EVENTINSTANCE*>(static_cast<uintptr_t>(0x80001001u));
    check(!HInst::from_host(synth, h), "High-bit synthetic handle rejected");
    int stack_var  = 42;
    auto* host_ptr = reinterpret_cast<FMOD_STUDIO_EVENTINSTANCE*>(&stack_var);
    if (sizeof(void*) > 4 && reinterpret_cast<uintptr_t>(host_ptr) > 0x7fffffffu)
        check(!HInst::from_host(host_ptr, h), "64-bit native stack pointer rejected");

    /* 3. Symbol table resolvers */
    check(
        fauxmod_lookup("fmod", "FMOD_System_Create") ==
            reinterpret_cast<void*>(FMOD_System_Create),
        "fauxmod_lookup resolves FMOD_System_Create"
    );
    check(
        fauxmod_lookup("fmodstudio", "FMOD_Studio_System_Create") ==
            reinterpret_cast<void*>(FMOD_Studio_System_Create),
        "fauxmod_lookup resolves FMOD_Studio_System_Create"
    );
    check(
        fauxmod_lookup("fmod_SDL", "FMOD_SDL_Register") ==
            reinterpret_cast<void*>(FMOD_SDL_Register),
        "fauxmod_lookup resolves FMOD_SDL_Register"
    );
#if FMOD_VERSION >= 0x00020000
    check(
        fauxmod_lookup("fmod", "FMOD5_System_Create") &&
            fauxmod_lookup("fmod", "FMOD5_System_CreateSound") &&
            fauxmod_lookup("fmod", "FMOD5_Channel_SetMute") &&
            fauxmod_lookup("fmod", "FMOD5_ChannelGroup_IsPlaying"),
        "fauxmod_lookup resolves FMOD5_* symbols on 2.x Host build"
    );
#endif

    /* 3b. Synthetic 1.10 ParameterInstance deduplication & reclamation */
    HInst ev1(0x00100010u), ev2(0x00100020u);
    faux_wire_param_desc pd {};
    pd.id    = { 0x11u, 0x22u };
    pd.index = 3;
    auto *p1 = AllocSynthParam(ev1, pd), *p1_dup = AllocSynthParam(ev1, pd);
    auto* p2 = AllocSynthParam(ev2, pd);
    check(
        p1 && p1 == p1_dup && p2 && p2 != p1, "AllocSynthParam deduplicates per-instance"
    );
    check(
        LookupSynthParam(p1) && LookupSynthParam(p2),
        "LookupSynthParam resolves active handles"
    );
    ReclaimSynthParams(ev1);
    check(
        !LookupSynthParam(p1) && LookupSynthParam(p2),
        "ReclaimSynthParams scopes to released instance"
    );
    ReclaimSynthParams(ev2);

    /* 4. Pre-start invalid handle rejection & Host-side ParseID */
    auto* bad =
        reinterpret_cast<FMOD_STUDIO_EVENTINSTANCE*>(static_cast<uintptr_t>(0x90000001u));
    check(
        FMOD_Studio_EventInstance_Start(bad) == FMOD_ERR_INVALID_HANDLE,
        "EventInstance_Start rejects non-Guest handle"
    );
    FMOD_GUID id {};
    check(
        FMOD_Studio_ParseID("{2a3e8428-920b-4e0e-8971-41c0a372a765}", &id) == FMOD_OK &&
            id.Data1 == 0x2a3e8428u && id.Data2 == 0x920bu && id.Data3 == 0x4e0eu &&
            id.Data4[0] == 0x89u && id.Data4[7] == 0x65u && !fauxmod_is_started(),
        "ParseID parses lowercase GUID on Host without starting WAMR"
    );
    check(
        FMOD_Studio_ParseID("{2A3E8428-920B-4E0E-8971-41C0A372A765}", &id) == FMOD_OK &&
            id.Data1 == 0x2a3e8428u && id.Data4[7] == 0x65u,
        "ParseID parses uppercase GUID on Host"
    );
    check(
        FMOD_Studio_ParseID("not-a-guid", &id) == FMOD_ERR_INVALID_PARAM,
        "ParseID rejects malformed GUID"
    );

    printf(
        "%s (%d failures)\n",
        failures ? "WIRE BOUNDARY TEST FAILED" : "WIRE BOUNDARY TEST PASSED",
        failures
    );
    return failures ? 1 : 0;
}
