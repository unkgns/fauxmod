/* bench_common.hpp - Shared benchmark bank loading, event selection, API cost,
 * and JSON output helpers for bench_native.cpp and bench_shim.cpp.
 *
 * Uses ../test/studio_discover.hpp (no libstdc++/libc++: calloc/realloc/free).
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "../test/studio_discover.hpp"

#include <sys/utsname.h>

namespace bench {

constexpr int kProbeBlocks = 64;

inline void fail(int* failures, const char* what, long detail)
{
    fprintf(stderr, "FAIL: %s (%ld)\n", what, detail);
    (*failures)++;
}

inline void print_json_str(const char* s)
{
    if (!s) {
        fputs("null", stdout);
        return;
    }
    putchar('"');
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; p++) {
        if (*p == '"' || *p == '\\') {
            putchar('\\');
            putchar(*p);
        } else if (*p < 0x20) {
            printf("\\u%04x", *p);
        } else {
            putchar(*p);
        }
    }
    putchar('"');
}

inline void print_json_field(const char* key, const char* val)
{
    printf("  \"%s\": ", key);
    print_json_str(val);
    puts(",");
}

inline void print_host_json()
{
    struct utsname un {};
    uname(&un);
    fputs("  \"host\": {\"os\": ", stdout);
    print_json_str(un.sysname);
    fputs(", \"arch\": ", stdout);
    print_json_str(un.machine);
    fputs(", \"release\": ", stdout);
    print_json_str(un.release);
    fputs("},\n", stdout);
}

struct LoadRun {
    double *load_ms = nullptr, *sample_ms = nullptr, *flush_ms_b = nullptr;
    int* events     = nullptr;
    double flush_ms = 0, flush_cpu_ms = 0, total_ms = 0, total_cpu_ms = 0;
    int ok = 0;

    bool init(int n)
    {
        auto sz    = static_cast<size_t>(n);
        load_ms    = static_cast<double*>(calloc(sz, sizeof(double)));
        sample_ms  = static_cast<double*>(calloc(sz, sizeof(double)));
        flush_ms_b = static_cast<double*>(calloc(sz, sizeof(double)));
        events     = static_cast<int*>(calloc(sz, sizeof(int)));
        return load_ms && sample_ms && flush_ms_b && events;
    }
    void destroy()
    {
        free(load_ms);
        free(sample_ms);
        free(flush_ms_b);
        free(events);
    }
};

inline void load_all_banks(
    FMOD_STUDIO_SYSTEM* sys, const char* dir, const ftest::PodVec<ftest::BankFile>& cat,
    LoadRun* run, int* failures
)
{
    double w0 = ftest::now_ms(), c0 = ftest::cpu_ms();
    run->ok          = 1;
    int total_events = 0;
    for (int i = 0; i < cat.len; i++) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, cat[i].name);
        FMOD_STUDIO_BANK* bank = nullptr;
        ftest::Timing t;
        t.start();
        FMOD_RESULT r = FMOD_Studio_System_LoadBankFile(
            sys, path, FMOD_STUDIO_LOAD_BANK_NORMAL, &bank
        );
        t.stop();
        run->load_ms[i] = t.wall_ms;
        if (r != FMOD_OK || !bank) {
            fail(failures, cat[i].name, r);
            run->ok = 0;
            continue;
        }

        r = FMOD_Studio_Bank_GetEventCount(bank, &run->events[i]);
        if (r != FMOD_OK) {
            fail(failures, "Bank_GetEventCount", r);
            run->ok = 0;
        } else if (cat[i].tier == 1 && run->events[i] != 0) {
            fail(failures, "strings bank events != 0", run->events[i]);
            run->ok = 0;
        } else total_events += run->events[i];

        if (cat[i].tier != 1) {
            t.start();
            r = FMOD_Studio_Bank_LoadSampleData(bank);
            t.stop();
            run->sample_ms[i] = t.wall_ms;
            if (r != FMOD_OK) {
                fail(failures, "Bank_LoadSampleData", r);
                run->ok = 0;
            }
        }
        t.start();
        r = FMOD_Studio_System_FlushSampleLoading(sys);
        t.stop();
        run->flush_ms_b[i] = t.wall_ms;
        if (r != FMOD_OK) {
            fail(failures, "FlushSampleLoading(bank)", r);
            run->ok = 0;
        }
    }
    ftest::Timing t;
    t.start();
    FMOD_RESULT r = FMOD_Studio_System_FlushSampleLoading(sys);
    t.stop();
    run->flush_ms     = t.wall_ms;
    run->flush_cpu_ms = t.cpu_ms;
    if (r != FMOD_OK) {
        fail(failures, "FlushSampleLoading", r);
        run->ok = 0;
    }
    if (total_events <= 0) {
        fail(failures, "total events across banks == 0", 0);
        run->ok = 0;
    }
    run->total_ms     = ftest::now_ms() - w0;
    run->total_cpu_ms = ftest::cpu_ms() - c0;
}

inline bool load_metadata_and_events(
    FMOD_STUDIO_SYSTEM* sys, const char* dir, const ftest::PodVec<ftest::BankFile>& cat,
    ftest::PodVec<ftest::EventInfo>& evs, int* failures
)
{
    ftest::PodVec<FMOD_STUDIO_BANK*> handles;
    for (int i = 0; i < cat.len; i++) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, cat[i].name);
        FMOD_STUDIO_BANK* b = nullptr;
        FMOD_RESULT r =
            FMOD_Studio_System_LoadBankFile(sys, path, FMOD_STUDIO_LOAD_BANK_NORMAL, &b);
        if (r != FMOD_OK || !b) {
            fail(failures, cat[i].name, r);
            return false;
        }
        if (auto* slot = handles.push_slot()) *slot = b;
    }
    FMOD_Studio_System_FlushSampleLoading(sys);
    ftest::collect_events(handles.data, handles.len, evs, true);
    if (evs.len == 0) {
        fail(failures, "no event:/ descriptions found", 0);
        return false;
    }
    return true;
}

inline bool select_api_event(
    FMOD_STUDIO_SYSTEM* sys, const ftest::PodVec<ftest::EventInfo>& evs, const char* ov,
    FMOD_STUDIO_BANK** bank_out, const char** path_out, int* failures
)
{
    if (ov && ov[0]) {
        FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
        FMOD_RESULT r                   = FMOD_Studio_System_GetEvent(sys, ov, &d);
        if (r != FMOD_OK || !d) {
            fail(failures, "GetEvent(--api-event)", r);
            return false;
        }
        *bank_out = evs[0].bank;
        for (int i = 0; i < evs.len; i++)
            if (evs[i].desc == d) {
                *bank_out = evs[i].bank;
                break;
            }
        *path_out = ov;
        return true;
    }
    *bank_out = evs[0].bank;
    *path_out = evs[0].path;
    return true;
}

template <class StepFn, class ChFn>
bool select_mix_event(
    FMOD_STUDIO_SYSTEM* sys, const ftest::PodVec<ftest::EventInfo>& evs, const char* ov,
    StepFn&& step_block, ChFn&& get_ch, FMOD_STUDIO_EVENTDESCRIPTION** desc_out,
    char* path_buf, size_t path_cap, int* failures
)
{
    if (ov && ov[0]) {
        FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
        FMOD_RESULT r                   = FMOD_Studio_System_GetEvent(sys, ov, &d);
        if (r != FMOD_OK || !d) {
            fail(failures, "GetEvent(--mix-event)", r);
            return false;
        }
        *desc_out = d;
        snprintf(path_buf, path_cap, "%s", ov);
        return true;
    }
    for (int i = 0; i < evs.len; i++) {
        if (evs[i].is_oneshot) continue;
        FMOD_STUDIO_EVENTDESCRIPTION* d = evs[i].desc;
        if (FMOD_Studio_EventDescription_LoadSampleData(d) != FMOD_OK ||
            FMOD_Studio_System_FlushSampleLoading(sys) != FMOD_OK)
            continue;
        FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
        if (FMOD_Studio_EventDescription_CreateInstance(d, &inst) != FMOD_OK || !inst) {
            FMOD_Studio_EventDescription_UnloadSampleData(d);
            continue;
        }
        FMOD_Studio_EventInstance_Start(inst);
        FMOD_Studio_System_FlushCommands(sys);
        bool step_ok = true;
        for (int k = 0; k < kProbeBlocks && step_ok; k++) step_ok = step_block();
        int ch                        = get_ch();
        FMOD_STUDIO_PLAYBACK_STATE st = FMOD_STUDIO_PLAYBACK_STOPPED;
        FMOD_Studio_EventInstance_GetPlaybackState(inst, &st);
        bool good = step_ok && ch > 0 && st != FMOD_STUDIO_PLAYBACK_STOPPED;

        FMOD_Studio_EventInstance_Stop(inst, FMOD_STUDIO_STOP_IMMEDIATE);
        FMOD_Studio_System_FlushCommands(sys);
        FMOD_Studio_EventInstance_Release(inst);
        for (int k = 0; k < kProbeBlocks && step_block() && get_ch() > 0; k++) {}
        if (good) {
            *desc_out = d;
            snprintf(path_buf, path_cap, "%s", evs[i].path);
            return true;
        }
        FMOD_Studio_EventDescription_UnloadSampleData(d);
        FMOD_Studio_System_FlushSampleLoading(sys);
        if (!step_ok) {
            fail(failures, "mixer step failed while probing looping event", i);
            return false;
        }
    }
    fail(failures, "no active looping event found (specify --mix-event)", 0);
    return false;
}

struct ApiResult {
    const char* name;
    double wall_ns, cpu_ns;
};

inline void measure_api_cost(
    FMOD_STUDIO_SYSTEM* sys, FMOD_STUDIO_BANK* bank, const char* ev, int n,
    ApiResult* out, int* nout, int* failures
)
{
    int idx  = 0;
    auto run = [&](const char* name, auto fn) {
        ftest::Timing t;
        int ok = 0;
        t.start();
        for (int i = 0; i < n; i++) {
            FMOD_RESULT r = fn();
            if (r != FMOD_OK) {
                fail(failures, name, r);
                break;
            }
            ok++;
        }
        t.stop();
        out[idx++] = { name, ok ? t.wall_ms * 1e6 / ok : -1.0,
                       ok ? t.cpu_ms * 1e6 / ok : -1.0 };
    };
    run("Studio_System_GetCoreSystem", [&] {
        FMOD_SYSTEM* c = nullptr;
#if FMOD_VERSION >= 0x00020000
        return FMOD_Studio_System_GetCoreSystem(sys, &c);
#else
        return FMOD_Studio_System_GetLowLevelSystem(sys, &c);
#endif
    });
    run("Studio_Bank_GetEventCount", [&] {
        int c = 0;
        return FMOD_Studio_Bank_GetEventCount(bank, &c);
    });
    run("Studio_System_GetEvent", [&] {
        FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
        return FMOD_Studio_System_GetEvent(sys, ev, &d);
    });
    *nout = idx;
}

inline void print_bank_runs_json(
    const ftest::PodVec<ftest::BankFile>& cat, const LoadRun* runs, int nrep
)
{
    puts("  \"bank_runs\": [");
    for (int r = 0; r < nrep; r++) {
        printf(
            "    {\"rep\": %d, \"ok\": %d, \"total_ms\": %.3f, \"total_cpu_ms\": %.3f, "
            "\"flush_ms\": %.3f, \"flush_cpu_ms\": %.3f, \"banks\": [",
            r, runs[r].ok, runs[r].total_ms, runs[r].total_cpu_ms, runs[r].flush_ms,
            runs[r].flush_cpu_ms
        );
        for (int b = 0; b < cat.len; b++) {
            printf("%s{\"name\": ", b ? ", " : "");
            print_json_str(cat[b].name);
            printf(
                ", \"load_ms\": %.3f, \"sample_ms\": %.3f, \"flush_ms\": %.3f, "
                "\"events\": %d}",
                runs[r].load_ms[b], runs[r].sample_ms[b], runs[r].flush_ms_b[b],
                runs[r].events[b]
            );
        }
        printf("]}%s\n", r + 1 < nrep ? "," : "");
    }
    puts("  ],");
}

inline void print_api_calls_json(const ApiResult* api, int napi)
{
    puts("  \"api_calls\": [");
    for (int i = 0; i < napi; i++)
        printf(
            "    {\"name\": \"%s\", \"wall_ns\": %.2f, \"cpu_ns\": %.2f}%s\n",
            api[i].name, api[i].wall_ns, api[i].cpu_ns, i + 1 < napi ? "," : ""
        );
    puts("  ],");
}

} // namespace bench
