/* thread_model_test.cpp - multi-host-thread WAMR cluster & LockDSP tests.
 *
 * Verifies:
 *   1. g_api_lock ownership tracking (IsApiLockHeld) across threads & recursion,
 *      plus clean rollback on failed fauxmod_start / invalid or empty WASM.
 *   2. Secondary host thread creates & initializes a threaded FMOD guest and
 *      exits cleanly before main releases the system and stops WAMR.
 *   3. FMOD_System_LockDSP holds g_api_lock until UnlockDSP (no ABBA deadlock),
 *      allows nested holder calls, and clears leaked depth on System_Release.
 *
 * Usage: fauxmod_thread_model_test [path/to/fmod203t.aot]
 *
 * SPDX-License-Identifier: MIT
 */
#include <fmod.h>
#include <fmod_studio.h>

#include "../src/core/core_internal.hpp"
#include "fauxmod.h"

#include <atomic>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failures++;
}

fauxmod_sink g_null_sink = {
    .name = "null_test_sink",
    .open = [](void*, int*, int*, int*, int, int) { return 0; },
    .close               = [](void*) {},
    .push                = [](void*, const void*, uint32_t bytes) { return bytes; },
    .queued_bytes        = nullptr,
    .user                = nullptr,
};

fauxmod_config make_cfg(const char* path, int log_level)
{
    fauxmod_config cfg {};
    cfg.module_path = path;
    cfg.module_name = path;
    cfg.sink        = &g_null_sink;
    cfg.log_level   = log_level;
    return cfg;
}

void test_lock_tracking()
{
    check(!faux::IsApiLockHeld(), "IsApiLockHeld is false outside ApiScope");
    {
        faux::ApiScope outer;
        check(faux::IsApiLockHeld(), "IsApiLockHeld is true inside ApiScope");
        {
            faux::ApiScope inner;
            check(faux::IsApiLockHeld(), "IsApiLockHeld stays true in nested ApiScope");
        }
        check(
            faux::IsApiLockHeld(), "IsApiLockHeld stays true after nested ApiScope exits"
        );

        struct Probe {
            std::atomic<int> ready { 0 };
            int held = 1;
        } p;
        pthread_t th {};
        pthread_create(
            &th, nullptr,
            [](void* arg) -> void* {
                auto* a = static_cast<Probe*>(arg);
                a->held = faux::IsApiLockHeld() ? 1 : 0;
                a->ready.store(1, std::memory_order_release);
                return nullptr;
            },
            &p
        );
        pthread_join(th, nullptr);
        check(
            p.ready.load(std::memory_order_acquire) == 1 && p.held == 0,
            "Other thread observes IsApiLockHeld == false while main holds lock"
        );
    }
    check(!faux::IsApiLockHeld(), "IsApiLockHeld is false after outer ApiScope exits");
}

void test_start_failure_rollback()
{
    auto expect_fail = [](fauxmod_config cfg, const char* label, const char* want_err) {
        cfg.sink      = &g_null_sink;
        cfg.log_level = 0;
        check(
            fauxmod_start(&cfg) < 0 && !fauxmod_is_started() && !faux::IsApiLockHeld(),
            label
        );
        if (want_err) {
            check(
                strstr(fauxmod_last_error(), want_err) != nullptr,
                "Missing wire exports sets diagnostic last_error"
            );
        }
    };

    fauxmod_config missing {};
    missing.module_path = "/nonexistent/fauxmod_missing_module.wasm";
    missing.module_name = "missing";
    expect_fail(missing, "Missing module fails cleanly and rolls back", nullptr);

    static const uint8_t garbage[16] = { 1, 2, 3, 4 };
    fauxmod_config bad_img {};
    bad_img.module_bytes     = garbage;
    bad_img.module_bytes_len = sizeof(garbage);
    bad_img.module_name      = "garbage";
    expect_fail(bad_img, "Invalid module image fails cleanly and rolls back", nullptr);

    static const uint8_t empty_wasm[8] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00
    };
    fauxmod_config no_exports {};
    no_exports.module_bytes     = empty_wasm;
    no_exports.module_bytes_len = sizeof(empty_wasm);
    no_exports.module_name      = "empty.wasm";
    expect_fail(
        no_exports, "Empty WASM fails on missing wire exports and rolls back",
        "missing guest export"
    );
}

void test_worker_init_then_exit(const char* mod_path)
{
    fauxmod_config cfg = make_cfg(mod_path, 1);
    check(fauxmod_start(&cfg) == 0, "Test 2: fauxmod_start succeeded");
    if (!fauxmod_is_started()) return;

    struct WorkerArgs {
        FMOD_STUDIO_SYSTEM* studio = nullptr;
        FMOD_RESULT create_res     = FMOD_ERR_INTERNAL;
        FMOD_RESULT init_res       = FMOD_ERR_INTERNAL;
    } wa;
    pthread_t th {};
    check(
        pthread_create(
            &th, nullptr,
            [](void* arg) -> void* {
                auto* a       = static_cast<WorkerArgs*>(arg);
                a->create_res = FMOD_Studio_System_Create(&a->studio, FMOD_VERSION);
                if (a->create_res == FMOD_OK && a->studio) {
                    a->init_res = FMOD_Studio_System_Initialize(
                        a->studio, 64, FMOD_STUDIO_INIT_NORMAL, FMOD_INIT_NORMAL, nullptr
                    );
                    if (a->init_res == FMOD_OK) FMOD_Studio_System_Update(a->studio);
                }
                return nullptr;
            },
            &wa
        ) == 0,
        "Test 2: spawned worker thread"
    );
    pthread_join(th, nullptr);

    check(
        wa.create_res == FMOD_OK && wa.studio != nullptr,
        "Test 2: worker created Studio system"
    );
    check(
        wa.init_res == FMOD_OK,
        "Test 2: worker initialized Studio system and exited cleanly"
    );
    if (wa.studio) {
        check(
            FMOD_Studio_System_Update(wa.studio) == FMOD_OK,
            "Test 2: main updated after worker exit"
        );
        check(
            FMOD_Studio_System_Release(wa.studio) == FMOD_OK,
            "Test 2: main released Studio system"
        );
    }
    fauxmod_stop();
    check(!fauxmod_is_started(), "Test 2: fauxmod_stop completed cleanly");
}

void test_lock_dsp_serialization(const char* mod_path)
{
    fauxmod_config cfg = make_cfg(mod_path, 1);
    check(fauxmod_start(&cfg) == 0, "Test 3: fauxmod_start succeeded (restart)");
    if (!fauxmod_is_started()) return;

    FMOD_SYSTEM* sys = nullptr;
#if FMOD_VERSION >= 0x00020000
    FMOD_RESULT cr = FMOD_System_Create(&sys, FMOD_VERSION);
#else
    FMOD_RESULT cr = FMOD_System_Create(&sys);
#endif
    check(cr == FMOD_OK && sys != nullptr, "Test 3: FMOD_System_Create succeeded");
    check(
        sys && FMOD_System_Init(sys, 64, FMOD_INIT_NORMAL, nullptr) == FMOD_OK,
        "Test 3: FMOD_System_Init succeeded"
    );

    FMOD_CHANNELGROUP* master = nullptr;
    check(
        sys && FMOD_System_GetMasterChannelGroup(sys, &master) == FMOD_OK && master,
        "Test 3: got master ChannelGroup"
    );

    if (sys && master) {
        check(
            FMOD_System_LockDSP(sys) == FMOD_OK && faux::IsApiLockHeld(),
            "Test 3: LockDSP succeeds and holds g_api_lock"
        );

        struct Contender {
            FMOD_CHANNELGROUP* master;
            std::atomic<int> entered { 0 };
            std::atomic<int> finished { 0 };
            FMOD_RESULT res = FMOD_ERR_INTERNAL;
        } ca { master };
        pthread_t th {};
        pthread_create(
            &th, nullptr,
            [](void* arg) -> void* {
                auto* a = static_cast<Contender*>(arg);
                a->entered.store(1, std::memory_order_release);
                a->res = FMOD_ChannelGroup_SetVolume(a->master, 0.5f);
                a->finished.store(1, std::memory_order_release);
                return nullptr;
            },
            &ca
        );

        while (!ca.entered.load(std::memory_order_acquire)) faux::SleepMs(1);
        faux::SleepMs(12);
        check(
            ca.finished.load(std::memory_order_acquire) == 0,
            "Test 3: contending thread blocked while LockDSP held"
        );

        float cur_vol = -1.0f;
        check(
            FMOD_ChannelGroup_GetVolume(master, &cur_vol) == FMOD_OK &&
                fabsf(cur_vol - 1.0f) < 0.01f,
            "Test 3: holder thread can make nested FMOD calls"
        );
        check(
            FMOD_System_UnlockDSP(sys) == FMOD_OK && !faux::IsApiLockHeld(),
            "Test 3: UnlockDSP releases g_api_lock"
        );

        pthread_join(th, nullptr);
        check(
            ca.finished == 1 && ca.res == FMOD_OK,
            "Test 3: contending thread completed after UnlockDSP"
        );
        float new_vol = -1.0f;
        check(
            FMOD_ChannelGroup_GetVolume(master, &new_vol) == FMOD_OK &&
                fabsf(new_vol - 0.5f) < 0.01f,
            "Test 3: contending thread's SetVolume(0.5) took effect"
        );

        check(
            FMOD_System_LockDSP(sys) == FMOD_OK && faux::IsApiLockHeld(),
            "Test 3: nested LockDSP #1"
        );
        check(
            FMOD_System_LockDSP(sys) == FMOD_OK && faux::IsApiLockHeld(),
            "Test 3: nested LockDSP #2"
        );
        check(
            FMOD_System_UnlockDSP(sys) == FMOD_OK && faux::IsApiLockHeld(),
            "Test 3: UnlockDSP #1 keeps lock"
        );
        check(
            FMOD_System_Release(sys) == FMOD_OK && !faux::IsApiLockHeld(),
            "Test 3: System_Release clears leaked DSP lock depth"
        );
        sys = nullptr;
    }

    if (sys) FMOD_System_Release(sys);
    fauxmod_stop();
    check(!fauxmod_is_started(), "Test 3: fauxmod_stop completed cleanly");
}

} // namespace

int main(int argc, char** argv)
{
    test_lock_tracking();
    test_start_failure_rollback();

    const char* mod = argc > 1 ? argv[1] : getenv("FAUXMOD_MODULE");
    if (mod && mod[0]) {
        printf("Running guest thread-model tests against %s\n", mod);
        test_worker_init_then_exit(mod);
        test_lock_dsp_serialization(mod);
    } else if (!g_failures) {
        printf(
            "THREAD MODEL TEST SKIPPED: host-only checks passed; pass a guest "
            "module path (e.g. guest/build/fmod203t.aot) or set FAUXMOD_MODULE\n"
        );
        return 77;
    }

    printf(
        "%s (%d failures)\n",
        g_failures ? "THREAD MODEL TEST FAILED" : "THREAD MODEL TEST PASSED",
        g_failures
    );
    return g_failures ? 1 : 0;
}
