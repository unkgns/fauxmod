/* smoke.cpp - Cross-generation C & C++ FMOD Studio smoke harness.
 *
 * Compiles against FMOD 1.10, 2.02/2.03, or 2.04 Host SDK headers and tests
 * any canonical-wire Guest module against an arbitrary directory of .bank files.
 * Optional env overrides: FAUXMOD_ALL_BANKS, FAUXMOD_PLAY_EVENT,
 * FAUXMOD_LOOP_EVENT, FAUXMOD_PARAM_EVENT, FAUXMOD_PARAM_NAME,
 * FAUXMOD_REQUIRE_SUSTAIN=1, FAUXMOD_THREADED, FAUXMOD_SKIP_RELEASE.
 *
 * SPDX-License-Identifier: MIT
 */
#include <fmod_studio.h>
#include <fmod_studio.hpp>
#include <stdbool.h>

#include "../src/core/core_internal.hpp"
#include "fauxmod_api.h"
#include "studio_discover.hpp"

#include <atomic>
#include <math.h>
#include <pthread.h>

namespace {

int g_failures = 0;

const char* env_str(const char* k)
{
    const char* v = getenv(k);
    return (v && v[0]) ? v : nullptr;
}

void sleep_ms(int ms)
{
    struct timespec ts { ms / 1000, static_cast<long>(ms % 1000) * 1000000L };
    nanosleep(&ts, nullptr);
}

void check(bool ok, const char* what, int detail = 0)
{
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", what, detail);
    if (!ok) g_failures++;
}

template <class Pred>
bool pump_until(FMOD_STUDIO_SYSTEM* sys, int timeout_ms, Pred&& pred)
{
    for (int elapsed = 0;; elapsed += 2) {
        if (FMOD_RESULT r = FMOD_Studio_System_Update(sys); r != FMOD_OK) {
            check(false, "System_Update", r);
            return false;
        }
        if (pred()) return true;
        if (elapsed >= timeout_ms) return false;
        sleep_ms(2);
    }
}

/* FMOD 1.10 / 2.x thin wrappers so smoke sections stay branch-free */
#if FMOD_VERSION >= 0x00020000
FMOD_RESULT api_get_param_count(FMOD_STUDIO_EVENTDESCRIPTION* d, int* n)
{
    return FMOD_Studio_EventDescription_GetParameterDescriptionCount(d, n);
}
FMOD_RESULT api_get_param_by_idx(
    FMOD_STUDIO_EVENTDESCRIPTION* d, int i, FMOD_STUDIO_PARAMETER_DESCRIPTION* p
)
{
    return FMOD_Studio_EventDescription_GetParameterDescriptionByIndex(d, i, p);
}
FMOD_RESULT api_get_param_by_name(
    FMOD_STUDIO_EVENTDESCRIPTION* d, const char* n, FMOD_STUDIO_PARAMETER_DESCRIPTION* p
)
{
    return FMOD_Studio_EventDescription_GetParameterDescriptionByName(d, n, p);
}
FMOD_RESULT api_set_param_name(FMOD_STUDIO_EVENTINSTANCE* i, const char* n, float v)
{
    return FMOD_Studio_EventInstance_SetParameterByName(i, n, v, 0);
}
FMOD_RESULT
api_get_param_name(FMOD_STUDIO_EVENTINSTANCE* i, const char* n, float* v, float* fv)
{
    return FMOD_Studio_EventInstance_GetParameterByName(i, n, v, fv);
}
FMOD_RESULT api_has_sustain(FMOD_STUDIO_EVENTDESCRIPTION* d, FMOD_BOOL* b)
{
    return FMOD_Studio_EventDescription_HasSustainPoint(d, b);
}
FMOD_RESULT api_key_off(FMOD_STUDIO_EVENTINSTANCE* i)
{
    return FMOD_Studio_EventInstance_KeyOff(i);
}
#else
FMOD_RESULT api_get_param_count(FMOD_STUDIO_EVENTDESCRIPTION* d, int* n)
{
    return FMOD_Studio_EventDescription_GetParameterCount(d, n);
}
FMOD_RESULT api_get_param_by_idx(
    FMOD_STUDIO_EVENTDESCRIPTION* d, int i, FMOD_STUDIO_PARAMETER_DESCRIPTION* p
)
{
    return FMOD_Studio_EventDescription_GetParameterByIndex(d, i, p);
}
FMOD_RESULT api_get_param_by_name(
    FMOD_STUDIO_EVENTDESCRIPTION* d, const char* n, FMOD_STUDIO_PARAMETER_DESCRIPTION* p
)
{
    return FMOD_Studio_EventDescription_GetParameter(d, n, p);
}
FMOD_RESULT api_set_param_name(FMOD_STUDIO_EVENTINSTANCE* i, const char* n, float v)
{
    return FMOD_Studio_EventInstance_SetParameterValue(i, n, v);
}
FMOD_RESULT
api_get_param_name(FMOD_STUDIO_EVENTINSTANCE* i, const char* n, float* v, float* fv)
{
    return FMOD_Studio_EventInstance_GetParameterValue(i, n, v, fv);
}
FMOD_RESULT api_has_sustain(FMOD_STUDIO_EVENTDESCRIPTION* d, FMOD_BOOL* b)
{
    return FMOD_Studio_EventDescription_HasCue(d, b);
}
FMOD_RESULT api_key_off(FMOD_STUDIO_EVENTINSTANCE* i)
{
    return FMOD_Studio_EventInstance_TriggerCue(i);
}
#endif

void test_contended_updates(FMOD_STUDIO_SYSTEM* studio, FMOD_SYSTEM* core)
{
    struct Ctx {
        FMOD_STUDIO_SYSTEM* studio;
        FMOD_SYSTEM* core;
        pthread_mutex_t mu;
        pthread_cond_t cv;
        int done       = 0;
        FMOD_RESULT sr = FMOD_ERR_INTERNAL, cr = FMOD_ERR_INTERNAL;
    } c { studio, core, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

    struct timespec dl {};
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += 2;

    faux::AcquireApiLock();
    pthread_t th {};
    int err = pthread_create(
        &th, nullptr,
        [](void* arg) -> void* {
            auto* a = static_cast<Ctx*>(arg);
            a->sr   = FMOD_Studio_System_Update(a->studio);
            a->cr   = FMOD_System_Update(a->core);
            pthread_mutex_lock(&a->mu);
            a->done = 1;
            pthread_cond_signal(&a->cv);
            pthread_mutex_unlock(&a->mu);
            return nullptr;
        },
        &c
    );
    check(err == 0, "create contended update caller", err);
    int completed = 0;
    if (err == 0) {
        pthread_mutex_lock(&c.mu);
        while (!c.done && pthread_cond_timedwait(&c.cv, &c.mu, &dl) == 0) {}
        completed = c.done;
        pthread_mutex_unlock(&c.mu);
    }
    faux::ReleaseApiLock();

    if (err == 0) {
        pthread_join(th, nullptr);
        check(
            completed && c.sr == FMOD_OK && c.cr == FMOD_OK,
            "public updates defer while API lock is held", completed
        );
    }
    pthread_cond_destroy(&c.cv);
    pthread_mutex_destroy(&c.mu);
}

void test_listener_and_mixer(FMOD_STUDIO_SYSTEM* system)
{
    for (int i = 0; i < 3; i++) FMOD_Studio_System_Update(system);
    uint64_t before = faux::GetRuntimeStats().mixed_frames;
    sleep_ms(120);
    uint64_t delta = faux::GetRuntimeStats().mixed_frames - before;
    check(
        delta >= 2048 && delta <= 16384,
        "demand-driven mixer advances at audio rate without frame updates",
        static_cast<int>(delta)
    );

    FMOD_3D_ATTRIBUTES attrs {}, back {};
    attrs.position  = { 1.5f, 2.5f, -3.5f };
    attrs.forward.z = 1.0f;
    attrs.up.y      = 1.0f;
#if FMOD_VERSION >= 0x00020000
    check(
        FMOD_Studio_System_SetListenerAttributes(system, 0, &attrs, nullptr) == FMOD_OK,
        "set listener attributes"
    );
    FMOD_RESULT r = FMOD_Studio_System_GetListenerAttributes(system, 0, &back, nullptr);
#else
    check(
        FMOD_Studio_System_SetListenerAttributes(system, 0, &attrs) == FMOD_OK,
        "set listener attributes"
    );
    FMOD_RESULT r = FMOD_Studio_System_GetListenerAttributes(system, 0, &back);
#endif
    check(
        r == FMOD_OK && fabsf(back.position.x - 1.5f) < 0.001f &&
            fabsf(back.position.y - 2.5f) < 0.001f &&
            fabsf(back.position.z + 3.5f) < 0.001f,
        "listener position round trip", static_cast<int>(back.position.x * 100)
    );
}

void load_banks(
    FMOD_STUDIO_SYSTEM* system, const char* dir, ftest::PodVec<FMOD_STUDIO_BANK*>& loaded,
    FMOD_STUDIO_BANK** strings_out
)
{
    ftest::PodVec<ftest::BankFile> disc;
    bool ok = ftest::discover_banks(dir, disc, true, 64);
    check(ok && disc.len > 0, "discover .bank files", disc.len);
    if (!ok) return;

    bool all = env_str("FAUXMOD_ALL_BANKS") != nullptr;
    int sel[64] {}, nsel = 0, sec = 0, mem_slot = -1, first_mst = -1;
    for (int i = 0; i < disc.len; i++) {
        if (disc[i].tier == 2 && !all && sec >= 2) continue;
        int slot    = nsel;
        sel[nsel++] = i;
        if (disc[i].tier == 2) {
            if (mem_slot < 0) mem_slot = slot;
            sec++;
        } else if (disc[i].tier == 0 && first_mst < 0) first_mst = slot;
    }
    if (mem_slot < 0) mem_slot = first_mst;

    int total_events = 0;
    for (int s = 0; s < nsel; s++) {
        const ftest::BankFile& bf = disc[sel[s]];
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, bf.name);
        struct LoadCtx {
            FMOD_STUDIO_SYSTEM* sys;
            const char* path;
            bool via_mem, is_str;
            FMOD_STUDIO_BANK* bank = nullptr;
            FMOD_RESULT res        = FMOD_OK;
            std::atomic<int> done { 0 };
        } ctx { system, path, s == mem_slot, bf.tier == 1 };

        double t0 = ftest::now_ms();
        pthread_t th {};
        int err = pthread_create(
            &th, nullptr,
            [](void* arg) -> void* {
                auto* c = static_cast<LoadCtx*>(arg);
                if (c->via_mem) {
                    void* buf    = nullptr;
                    uint32_t len = 0;
                    if (faux::ReadHostFileAll(c->path, &buf, &len) == 0) {
                        c->res = FMOD_Studio_System_LoadBankMemory(
                            c->sys, static_cast<const char*>(buf), static_cast<int>(len),
                            FMOD_STUDIO_LOAD_MEMORY_POINT, FMOD_STUDIO_LOAD_BANK_NORMAL,
                            &c->bank
                        );
                        memset(buf, 0xA5, len);
                        free(buf);
                    } else {
                        c->res = FMOD_ERR_FILE_NOTFOUND;
                    }
                } else {
                    c->res = FMOD_Studio_System_LoadBankFile(
                        c->sys, c->path, FMOD_STUDIO_LOAD_BANK_NORMAL, &c->bank
                    );
                }
                if (c->res == FMOD_OK && !c->is_str)
                    c->res = FMOD_Studio_Bank_LoadSampleData(c->bank);
                c->done.store(1, std::memory_order_release);
                return nullptr;
            },
            &ctx
        );
        check(err == 0, "bank loader thread creation", err);
        if (err != 0) return;
        while (!ctx.done.load(std::memory_order_acquire)) {
            if (FMOD_Studio_System_Update(system) != FMOD_OK) g_failures++;
            sleep_ms(2);
        }
        pthread_join(th, nullptr);
        printf(
            "bank load (%s) %s: %.1f ms\n", ctx.via_mem ? "memory-point" : "wasi-file",
            bf.name, ftest::now_ms() - t0
        );
        check(ctx.res == FMOD_OK && ctx.bank != nullptr, bf.name, ctx.res);
        if (ctx.res != FMOD_OK || !ctx.bank) continue;

        int ec = 0;
        if (FMOD_Studio_Bank_GetEventCount(ctx.bank, &ec) == FMOD_OK) total_events += ec;
        printf("     %s: events=%d\n", bf.name, ec);
        if (bf.tier == 1 && !*strings_out) *strings_out = ctx.bank;
        if (auto* slot = loaded.push_slot()) *slot = ctx.bank;
    }
    check(total_events > 0, "loaded banks contain events", total_events);
    if (!*strings_out) {
        for (int b = 0; b < loaded.len; b++) {
            int sc = 0;
            if (FMOD_Studio_Bank_GetStringCount(loaded[b], &sc) == FMOD_OK && sc > 0) {
                *strings_out = loaded[b];
                break;
            }
        }
    }
}

void test_banks_and_strings(
    FMOD_STUDIO_SYSTEM* system, int loaded_count, FMOD_STUDIO_BANK* strings_bank
)
{
    int count = -1, listed = -1;
    FMOD_RESULT r = FMOD_Studio_System_GetBankCount(system, &count);
    check(r == FMOD_OK && count >= loaded_count, "GetBankCount", count);
    auto** list = static_cast<FMOD_STUDIO_BANK**>(
        calloc(static_cast<size_t>(count > 0 ? count : 1), sizeof(FMOD_STUDIO_BANK*))
    );
    r = FMOD_Studio_System_GetBankList(system, list, count > 0 ? count : 1, &listed);
    check(r == FMOD_OK && listed == count, "GetBankList", listed);

    if (r == FMOD_OK && listed > 0) {
        FMOD_GUID id {};
        char bpath[512] {}, idstr[64] {};
        int ret = 0, q_ret = 0;
        FMOD_STUDIO_BANK *by_path = nullptr, *by_id = nullptr;
        check(FMOD_Studio_Bank_GetID(list[0], &id) == FMOD_OK, "Bank_GetID");
        r = FMOD_Studio_Bank_GetPath(list[0], bpath, sizeof(bpath), &ret);
        check(r == FMOD_OK && ret > 0, "Bank_GetPath", ret);
        check(
            FMOD_Studio_System_GetBank(system, bpath, &by_path) == FMOD_OK &&
                by_path == list[0],
            "GetBank(path)"
        );
        snprintf(
            idstr, sizeof(idstr), "{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
            id.Data1, id.Data2, id.Data3, id.Data4[0], id.Data4[1], id.Data4[2],
            id.Data4[3], id.Data4[4], id.Data4[5], id.Data4[6], id.Data4[7]
        );
        memset(&id, 0, sizeof(id));
        check(FMOD_Studio_ParseID(idstr, &id) == FMOD_OK, "ParseID");
        check(
            FMOD_Studio_System_GetBankByID(system, &id, &by_id) == FMOD_OK &&
                by_id == list[0],
            "GetBankByID"
        );

        r = FMOD_Studio_Bank_GetPath(list[0], nullptr, 0, &q_ret);
        check(
            (r == FMOD_OK || r == FMOD_ERR_TRUNCATED) && q_ret == ret,
            "Bank_GetPath(NULL, 0) full length", q_ret
        );
        if (ret > 6) {
            char tiny[6] {};
            int t_ret = 0;
            r         = FMOD_Studio_Bank_GetPath(list[0], tiny, sizeof(tiny), &t_ret);
            check(
                r == FMOD_ERR_TRUNCATED && t_ret == ret && strncmp(tiny, bpath, 5) == 0 &&
                    !tiny[5],
                "Bank_GetPath truncation", t_ret
            );
            memset(tiny, 0, sizeof(tiny));
            r = FMOD_Studio_System_LookupPath(system, &id, tiny, sizeof(tiny), &t_ret);
            check(
                r == FMOD_ERR_TRUNCATED && t_ret == ret && strncmp(tiny, bpath, 5) == 0 &&
                    !tiny[5],
                "LookupPath truncation", t_ret
            );
            r = FMOD_Studio_System_LookupPath(system, &id, nullptr, 0, &q_ret);
            check(
                (r == FMOD_OK || r == FMOD_ERR_TRUNCATED) && q_ret == ret,
                "LookupPath(NULL, 0) full length", q_ret
            );
        }

        if (strings_bank) {
            int scount = 0, pick = -1, sfull = 0;
            FMOD_GUID sid_full {};
            char spath[512] {};
            if (FMOD_Studio_Bank_GetStringCount(strings_bank, &scount) == FMOD_OK &&
                scount > 0) {
                for (int i = 0; i < scount && i < 64; i++) {
                    int len = 0;
                    if (FMOD_Studio_Bank_GetStringInfo(
                            strings_bank, i, &sid_full, spath, sizeof(spath), &len
                        ) == FMOD_OK &&
                        len > 6) {
                        pick  = i;
                        sfull = len;
                        break;
                    }
                }
                check(pick >= 0, "Bank_GetStringInfo full (>6)", sfull);
                if (pick >= 0) {
                    FMOD_GUID sid {};
                    char stiny[6] {};
                    int sq = 0, st = 0;
                    r = FMOD_Studio_Bank_GetStringInfo(
                        strings_bank, pick, nullptr, nullptr, 0, &sq
                    );
                    check(
                        (r == FMOD_OK || r == FMOD_ERR_TRUNCATED) && sq == sfull,
                        "Bank_GetStringInfo(NULL, 0) full length", sq
                    );
                    r = FMOD_Studio_Bank_GetStringInfo(
                        strings_bank, pick, &sid, stiny, sizeof(stiny), &st
                    );
                    check(
                        r == FMOD_ERR_TRUNCATED && st == sfull &&
                            memcmp(&sid, &sid_full, sizeof(sid)) == 0 &&
                            strncmp(stiny, spath, 5) == 0 && !stiny[5],
                        "Bank_GetStringInfo truncation + id", st
                    );
                }
            }
        } else {
            puts("skip Bank_GetStringInfo truncation (no strings bank)");
        }
#if FMOD_VERSION >= 0x00020000
        FMOD_STUDIO_BUS* bus = nullptr;
        if (FMOD_Studio_System_GetBus(system, "bus:/", &bus) == FMOD_OK && bus)
            check(
                FMOD_Studio_Bus_SetPortIndex(bus, 0) == FMOD_ERR_UNSUPPORTED,
                "Bus_SetPortIndex returns UNSUPPORTED"
            );
#endif
    }
    free(list);
}

void test_sustain(FMOD_STUDIO_SYSTEM* system, const ftest::PodVec<ftest::EventInfo>& evs)
{
    int queried = 0;
    bool done   = false;
    for (int i = 0; i < evs.len; i++) {
        FMOD_BOOL cue = 0;
        if (api_has_sustain(evs[i].desc, &cue) != FMOD_OK) continue;
        queried++;
        if (!cue || done) continue;
        FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
        if (FMOD_Studio_EventDescription_CreateInstance(evs[i].desc, &inst) == FMOD_OK &&
            inst) {
            FMOD_Studio_EventInstance_Start(inst);
            pump_until(system, 100, [&] {
                FMOD_STUDIO_PLAYBACK_STATE st = FMOD_STUDIO_PLAYBACK_STOPPED;
                return FMOD_Studio_EventInstance_GetPlaybackState(inst, &st) == FMOD_OK &&
                       st == FMOD_STUDIO_PLAYBACK_PLAYING;
            });
            FMOD_RESULT r = api_key_off(inst);
            check(r == FMOD_OK, "trigger cue / key-off on sustain event", r);
            FMOD_Studio_EventInstance_Stop(inst, FMOD_STUDIO_STOP_IMMEDIATE);
            FMOD_Studio_EventInstance_Release(inst);
            done = true;
        }
    }
    if (!done) {
        const char* req = env_str("FAUXMOD_REQUIRE_SUSTAIN");
        if (req && strcmp(req, "1") == 0) check(false, "sustain event required", queried);
        else
            printf("skip sustain event key-off (none found across %d events)\n", queried);
    }
}

FMOD_STUDIO_EVENTDESCRIPTION* test_playback_pcm(
    FMOD_STUDIO_SYSTEM* system, const ftest::PodVec<ftest::EventInfo>& evs,
    char* path_out, size_t path_cap
)
{
    FMOD_STUDIO_EVENTDESCRIPTION* missing = nullptr;
    FMOD_RESULT r =
        FMOD_Studio_System_GetEvent(system, "event:/fauxmod/does-not-exist", &missing);
    check(r == FMOD_ERR_EVENT_NOTFOUND, "nonexistent event rejected", r);

    const char* ov = env_str("FAUXMOD_PLAY_EVENT");
    FMOD_STUDIO_EVENTDESCRIPTION* cands[8] {};
    const char* paths[8] {};
    int ncands = 0;
    if (ov) {
        FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
        r                               = FMOD_Studio_System_GetEvent(system, ov, &d);
        check(r == FMOD_OK && d, "lookup FAUXMOD_PLAY_EVENT", r);
        if (d) {
            cands[ncands]   = d;
            paths[ncands++] = ov;
        }
    } else {
        for (int pass = 0; pass < 2 && ncands < 8; pass++) {
            for (int i = 0; i < evs.len && ncands < 8; i++) {
                if ((pass == 0) != (evs[i].length_ms > 0)) continue;
                cands[ncands]   = evs[i].desc;
                paths[ncands++] = evs[i].path;
            }
        }
    }

    FMOD_STUDIO_EVENTDESCRIPTION* picked = nullptr;
    uint64_t produced                    = 0;
    for (int c = 0; c < ncands; c++) {
        FMOD_Studio_EventDescription_LoadSampleData(cands[c]);
        FMOD_Studio_System_FlushSampleLoading(system);
        FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
        if (FMOD_Studio_EventDescription_CreateInstance(cands[c], &inst) != FMOD_OK ||
            !inst)
            continue;

        uint64_t before = faux::GetRuntimeStats().pcm_bytes_out;
        float vol = -1.0f, fvol = -1.0f;
        FMOD_Studio_EventInstance_SetVolume(inst, 0.5f);
        FMOD_RESULT vr = FMOD_Studio_EventInstance_GetVolume(inst, &vol, &fvol);
        FMOD_RESULT sr = FMOD_Studio_EventInstance_Start(inst);
        pump_until(system, 800, [&] {
            return faux::GetRuntimeStats().pcm_bytes_out > before;
        });
        FMOD_RESULT stop_r =
            FMOD_Studio_EventInstance_Stop(inst, FMOD_STUDIO_STOP_IMMEDIATE);
        FMOD_Studio_System_FlushCommands(system);
        FMOD_STUDIO_PLAYBACK_STATE st = FMOD_STUDIO_PLAYBACK_PLAYING;
        pump_until(system, 200, [&] {
            return FMOD_Studio_EventInstance_GetPlaybackState(inst, &st) == FMOD_OK &&
                   st == FMOD_STUDIO_PLAYBACK_STOPPED;
        });
        FMOD_RESULT rel_r = FMOD_Studio_EventInstance_Release(inst);
        produced          = faux::GetRuntimeStats().pcm_bytes_out - before;

        if (produced > 0 || ov) {
            picked = cands[c];
            snprintf(path_out, path_cap, "%s", paths[c]);
            char got[512] {};
            int ret = 0;
            check(
                FMOD_Studio_EventDescription_GetPath(picked, got, sizeof(got), &ret) ==
                        FMOD_OK &&
                    strcmp(got, path_out) == 0,
                "event path round trip", ret
            );
            check(
                vr == FMOD_OK && fabsf(vol - 0.5f) < 0.001f, "volume 0.5 round trip",
                static_cast<int>(vol * 1000)
            );
            check(
                sr == FMOD_OK && stop_r == FMOD_OK &&
                    st == FMOD_STUDIO_PLAYBACK_STOPPED && rel_r == FMOD_OK,
                "start/stop/release playback lifecycle", st
            );
            break;
        }
    }
    printf(
        "     PCM produced during %s: %llu bytes\n", path_out[0] ? path_out : "<none>",
        static_cast<unsigned long long>(produced)
    );
    check(picked && produced > 0, "playback event produced PCM", produced > 0);

    if (picked) {
        float dmin = -1.0f, dmax = -1.0f;
#if FMOD_VERSION >= 0x00020400
        r = FMOD_Studio_EventDescription_GetMinMaxDistance(picked, &dmin, &dmax, true);
#elif FMOD_VERSION >= 0x00020000
        r = FMOD_Studio_EventDescription_GetMinMaxDistance(picked, &dmin, &dmax);
#else
        r = FMOD_Studio_EventDescription_GetMinimumDistance(picked, &dmin);
        if (r == FMOD_OK)
            r = FMOD_Studio_EventDescription_GetMaximumDistance(picked, &dmax);
#endif
        check(
            r == FMOD_OK && dmax >= dmin, "EventDescription distance bounds",
            static_cast<int>(dmax)
        );
    }
    return picked;
}

float choose_param_target(const FMOD_STUDIO_PARAMETER_DESCRIPTION& pd)
{
    float mid = pd.minimum + 0.5f * (pd.maximum - pd.minimum);
#if FMOD_VERSION >= 0x00020000
    if (pd.flags & (FMOD_STUDIO_PARAMETER_DISCRETE | FMOD_STUDIO_PARAMETER_LABELED)) {
        float lo = ceilf(pd.minimum), hi = floorf(pd.maximum);
        float c = floorf(mid + 0.5f);
        if (c < lo) c = lo;
        if (c > hi) c = hi;
        if (fabsf(c - pd.defaultvalue) >= 0.5f) return c;
        return fabsf(hi - pd.defaultvalue) >= 0.5f ? hi : lo;
    }
#endif
    if (fabsf(mid - pd.defaultvalue) >= 1e-4f) return mid;
    return fabsf(pd.maximum - pd.defaultvalue) >= 1e-4f ? pd.maximum : pd.minimum;
}

bool test_parameters(
    FMOD_STUDIO_SYSTEM* system, const ftest::PodVec<ftest::EventInfo>& evs, char* ev_out,
    size_t ev_cap, char* pn_out, size_t pn_cap, float* tgt_out
)
{
    const char *ov_ev = env_str("FAUXMOD_PARAM_EVENT"),
               *ov_pn = env_str("FAUXMOD_PARAM_NAME");
    bool found        = false;
    FMOD_STUDIO_PARAMETER_DESCRIPTION pd {};

    if (ov_ev && ov_pn) {
        FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
        FMOD_RESULT r                   = FMOD_Studio_System_GetEvent(system, ov_ev, &d);
        check(r == FMOD_OK && d, "lookup FAUXMOD_PARAM_EVENT", r);
        if (d && (r = api_get_param_by_name(d, ov_pn, &pd)) == FMOD_OK) {
            snprintf(ev_out, ev_cap, "%s", ov_ev);
            snprintf(pn_out, pn_cap, "%s", ov_pn);
            *tgt_out = choose_param_target(pd);
            found    = true;
        } else {
            check(false, "lookup FAUXMOD_PARAM_NAME", r);
        }
    } else {
        for (int i = 0; i < evs.len && !found; i++) {
            int n = 0;
            if (api_get_param_count(evs[i].desc, &n) != FMOD_OK) continue;
            for (int p = 0; p < n; p++) {
                if (api_get_param_by_idx(evs[i].desc, p, &pd) != FMOD_OK) continue;
#if FMOD_VERSION >= 0x00020000
                if (pd.flags &
                    (FMOD_STUDIO_PARAMETER_READONLY | FMOD_STUDIO_PARAMETER_AUTOMATIC |
                     FMOD_STUDIO_PARAMETER_GLOBAL))
                    continue;
#endif
                if (!pd.name || !pd.name[0] ||
                    pd.type != FMOD_STUDIO_PARAMETER_GAME_CONTROLLED ||
                    !(pd.maximum > pd.minimum))
                    continue;
                snprintf(ev_out, ev_cap, "%s", evs[i].path);
                snprintf(pn_out, pn_cap, "%s", pd.name);
                *tgt_out = choose_param_target(pd);
                found    = true;
                break;
            }
        }
    }
    if (!found) {
        puts("skip parameter round-trip (no writable game-controlled parameter found)");
        return false;
    }

    FMOD_STUDIO_EVENTDESCRIPTION* desc = nullptr;
    FMOD_STUDIO_EVENTINSTANCE* inst    = nullptr;
    float val = -1.0f, fval = -1.0f;
    FMOD_RESULT r = FMOD_Studio_System_GetEvent(system, ev_out, &desc);
    check(r == FMOD_OK && desc, "lookup parameterized event", r);
    if (!desc || FMOD_Studio_EventDescription_CreateInstance(desc, &inst) != FMOD_OK ||
        !inst) {
        check(false, "create parameterized instance");
        return false;
    }

    r = api_get_param_by_name(desc, pn_out, &pd);
    check(
        r == FMOD_OK && pd.name && strcmp(pd.name, pn_out) == 0, "GetParameterByName", r
    );
#if FMOD_VERSION >= 0x00020000
    check(
        FMOD_Studio_EventInstance_SetParameterByID(inst, pd.id, *tgt_out, 0) == FMOD_OK,
        "SetParameterByID"
    );
    FMOD_Studio_System_FlushCommands(system);
    r = FMOD_Studio_EventInstance_GetParameterByID(inst, pd.id, &val, &fval);
    check(
        r == FMOD_OK && fabsf(val - *tgt_out) < 0.01f, "GetParameterByID round trip",
        static_cast<int>(val * 1000)
    );
#else
    FMOD_STUDIO_PARAMETERINSTANCE* pinst = nullptr;
    r = FMOD_Studio_EventInstance_GetParameter(inst, pn_out, &pinst);
    check(r == FMOD_OK && pinst, "EventInstance_GetParameter", r);
    if (pinst) {
        check(
            FMOD_Studio_ParameterInstance_SetValue(pinst, *tgt_out) == FMOD_OK,
            "ParameterInstance_SetValue"
        );
        FMOD_Studio_System_FlushCommands(system);
        r = FMOD_Studio_ParameterInstance_GetValue(pinst, &val);
        check(
            r == FMOD_OK && fabsf(val - *tgt_out) < 0.01f,
            "ParameterInstance_GetValue round trip", static_cast<int>(val * 1000)
        );
    }
#endif
    r = api_get_param_name(inst, "fauxmod_missing_parameter", &val, &fval);
    check(r == FMOD_ERR_EVENT_NOTFOUND, "missing parameter rejected", r);
    FMOD_Studio_EventInstance_Release(inst);
    return true;
}

void test_channel_control(
    FMOD_STUDIO_SYSTEM* system, FMOD::System* cpp_core,
    const ftest::PodVec<ftest::EventInfo>& evs, FMOD_STUDIO_EVENTDESCRIPTION* play_desc
)
{
    FMOD_STUDIO_EVENTDESCRIPTION* cands[9] {};
    int ncands = 0;
    if (const char* ov = env_str("FAUXMOD_LOOP_EVENT")) {
        FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
        if (FMOD_Studio_System_GetEvent(system, ov, &d) == FMOD_OK && d)
            cands[ncands++] = d;
    } else {
        for (int i = 0; i < evs.len && ncands < 8; i++)
            if (!evs[i].is_oneshot) cands[ncands++] = evs[i].desc;
        if (play_desc) cands[ncands++] = play_desc;
    }

    auto find_ch = [&]() -> FMOD::Channel* {
        for (int i = 0; i < 128; i++) {
            FMOD::Channel* c = nullptr;
            bool pl          = false;
            if (cpp_core->getChannel(i, &c) == FMOD_OK && c &&
                c->isPlaying(&pl) == FMOD_OK && pl)
                return c;
        }
        return nullptr;
    };

    FMOD::Channel* active_ch               = nullptr;
    FMOD_STUDIO_EVENTINSTANCE* active_inst = nullptr;
    for (int c = 0; c < ncands && !active_ch; c++) {
        FMOD_Studio_EventDescription_LoadSampleData(cands[c]);
        FMOD_Studio_System_FlushSampleLoading(system);
        FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
        if (FMOD_Studio_EventDescription_CreateInstance(cands[c], &inst) != FMOD_OK ||
            !inst)
            continue;
        FMOD_Studio_EventInstance_Start(inst);
        pump_until(system, 150, [&] {
            active_ch = find_ch();
            return active_ch != nullptr;
        });
        if (active_ch) {
            active_inst = inst;
        } else {
            FMOD_Studio_EventInstance_Stop(inst, FMOD_STUDIO_STOP_IMMEDIATE);
            FMOD_Studio_System_FlushCommands(system);
            FMOD_Studio_EventInstance_Release(inst);
        }
    }
    check(
        active_ch != nullptr, "find active Core Channel during playback",
        active_ch != nullptr
    );

    if (active_ch) {
        FMOD::ChannelControl* cc = active_ch;
        float vol                = -1.0f;
        bool muted = false, playing = false;
        void* tag = reinterpret_cast<void*>(static_cast<uintptr_t>(0xCAFEBABEu));
        void *got = nullptr, *c_tag = nullptr;
        bool ok = cc->setVolume(0.42f) == FMOD_OK && cc->getVolume(&vol) == FMOD_OK &&
                  fabsf(vol - 0.42f) < 0.001f && cc->setMute(true) == FMOD_OK &&
                  cc->getMute(&muted) == FMOD_OK && muted &&
                  cc->isPlaying(&playing) == FMOD_OK && playing &&
                  cc->setUserData(tag) == FMOD_OK && cc->getUserData(&got) == FMOD_OK &&
                  got == tag &&
                  FMOD_Channel_GetUserData(
                      reinterpret_cast<FMOD_CHANNEL*>(active_ch), &c_tag
                  ) == FMOD_OK &&
                  c_tag == tag;
        cc->setUserData(nullptr);
        check(ok, "C++ ChannelControl on active Channel", static_cast<int>(vol * 100));
    }

    FMOD::ChannelGroup* master = nullptr;
    FMOD_RESULT r              = cpp_core->getMasterChannelGroup(&master);
    check(r == FMOD_OK && master, "getMasterChannelGroup", r);
    if (master) {
        FMOD::ChannelControl* cc = master;
        float vol                = -1.0f;
        bool muted = false, playing = false;
        bool ok = cc->setVolume(0.75f) == FMOD_OK && cc->getVolume(&vol) == FMOD_OK &&
                  fabsf(vol - 0.75f) < 0.001f && cc->setMute(true) == FMOD_OK &&
                  cc->getMute(&muted) == FMOD_OK && muted &&
                  cc->isPlaying(&playing) == FMOD_OK && playing;
        cc->setMute(false);
        cc->setVolume(1.0f);
        check(
            ok, "C++ ChannelControl on master ChannelGroup", static_cast<int>(vol * 100)
        );
    }
    if (active_inst) {
        FMOD_Studio_EventInstance_Stop(active_inst, FMOD_STUDIO_STOP_IMMEDIATE);
        FMOD_Studio_System_FlushCommands(system);
        FMOD_Studio_EventInstance_Release(active_inst);
        FMOD_Studio_System_Update(system);
    }
}

void test_userdata_and_threads(
    FMOD_STUDIO_SYSTEM* system, FMOD_STUDIO_EVENTDESCRIPTION* play_desc,
    const char* stress_ev, const char* stress_param, float stress_tgt
)
{
    bool ud_ok = play_desc != nullptr;
    if (play_desc) {
        for (int i = 0; i < 600; i++) {
            FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
            void *ud  = reinterpret_cast<void*>(static_cast<uintptr_t>(0x10000 + i)),
                 *got = nullptr;
            if (FMOD_Studio_EventDescription_CreateInstance(play_desc, &inst) !=
                    FMOD_OK ||
                !inst) {
                ud_ok = false;
                break;
            }
            FMOD_Studio_EventInstance_SetUserData(inst, ud);
            FMOD_Studio_EventInstance_GetUserData(inst, &got);
            if (got != ud) ud_ok = false;
            if ((i % 32) == 31)
                FMOD_Studio_EventDescription_ReleaseAllInstances(play_desc);
            else FMOD_Studio_EventInstance_Release(inst);
        }
        FMOD_Studio_EventDescription_ReleaseAllInstances(play_desc);
        FMOD_Studio_System_Update(system);
    }
    check(ud_ok, "userdata slot reclamation over 600 instance lifecycles", ud_ok);

    if (!env_str("FAUXMOD_THREADED") || !stress_ev || !stress_ev[0]) return;
    struct StressCtx {
        FMOD_STUDIO_SYSTEM* sys;
        const char *ev, *pn;
        float tgt;
        int fails = 0;
        std::atomic<int> done { 0 };
    } tc { system, stress_ev, stress_param, stress_tgt };

    pthread_t th {};
    pthread_create(
        &th, nullptr,
        [](void* arg) -> void* {
            auto* c = static_cast<StressCtx*>(arg);
            for (int i = 0; i < 300; i++) {
                FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
                FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
                if (FMOD_Studio_System_GetEvent(c->sys, c->ev, &d) != FMOD_OK || !d) {
                    c->fails++;
                    continue;
                }
                if (c->pn) {
                    FMOD_STUDIO_PARAMETER_DESCRIPTION pd {};
                    if (api_get_param_by_name(d, c->pn, &pd) != FMOD_OK) c->fails++;
                }
                if (FMOD_Studio_EventDescription_CreateInstance(d, &inst) != FMOD_OK ||
                    !inst) {
                    c->fails++;
                    continue;
                }
                if (c->pn) {
                    float v = -1.0f, fv = -1.0f;
                    if (api_set_param_name(inst, c->pn, c->tgt) != FMOD_OK ||
                        api_get_param_name(inst, c->pn, &v, &fv) != FMOD_OK ||
                        fabsf(v - c->tgt) > 0.01f)
                        c->fails++;
                }
                FMOD_Studio_EventInstance_Release(inst);
            }
            c->done.store(1, std::memory_order_release);
            return nullptr;
        },
        &tc
    );
    while (!tc.done.load(std::memory_order_acquire)) {
        FMOD_Studio_System_Update(system);
        sleep_ms(2);
    }
    pthread_join(th, nullptr);
    check(tc.fails == 0, "concurrent API from background thread", tc.fails);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        fprintf(
            stderr,
            "usage: %s <module.aot|module.wasm|auto> <banks_dir> [fmod_version]\n",
            argv[0]
        );
        return 2;
    }
    const char *module = argv[1], *banks_dir = argv[2];
    unsigned int version = argc > 3
                             ? static_cast<unsigned int>(strtoul(argv[3], nullptr, 0))
                             : static_cast<unsigned int>(FMOD_VERSION);

    printf(
        "== start shim on %s (Host FMOD_VERSION=0x%08x, arg=0x%08x)\n", module,
        static_cast<unsigned>(FMOD_VERSION), version
    );
    if (strcmp(module, "auto") != 0) {
        fauxmod_config cfg {};
        cfg.module_path = cfg.module_name = module;
        cfg.log_level                     = 2;
        cfg.stack_size                    = 512u * 1024u;
        cfg.exec_stack_size               = 256u * 1024u;
        if (fauxmod_start(&cfg) != 0) {
            printf("FAIL shim start: %s\n", fauxmod_last_error());
            return 1;
        }
    }

    FMOD::Studio::System* cpp_sys = nullptr;
    FMOD_RESULT r                 = FMOD::Studio::System::create(&cpp_sys, version);
    auto* system                  = reinterpret_cast<FMOD_STUDIO_SYSTEM*>(cpp_sys);
    check(r == FMOD_OK && system, "FMOD::Studio::System::create (C++ ABI)", r);
    if (!system) return 1;

    FMOD::System* cpp_core = nullptr;
#if FMOD_VERSION >= 0x00020000
    r = cpp_sys->getCoreSystem(&cpp_core);
#else
    r = cpp_sys->getLowLevelSystem(&cpp_core);
#endif
    auto* core = reinterpret_cast<FMOD_SYSTEM*>(cpp_core);
    check(r == FMOD_OK && core, "get core/lowlevel system", r);

    r = cpp_sys->initialize(128, FMOD_STUDIO_INIT_NORMAL, FMOD_INIT_NORMAL, nullptr);
    check(r == FMOD_OK, "Studio::System::initialize", r);
    if (r != FMOD_OK) return 1;

    test_contended_updates(system, core);
    test_listener_and_mixer(system);

    ftest::PodVec<FMOD_STUDIO_BANK*> loaded;
    FMOD_STUDIO_BANK* strings_bank = nullptr;
    load_banks(system, banks_dir, loaded, &strings_bank);
    if (loaded.len == 0) return 1;
    test_banks_and_strings(system, loaded.len, strings_bank);

    ftest::PodVec<ftest::EventInfo> evs;
    ftest::collect_events(loaded.data, loaded.len, evs, false);
    check(evs.len > 0, "enumerate non-snapshot events", evs.len);

    test_sustain(system, evs);
    char play_path[512] {}, param_ev[512] {}, param_name[256] {};
    float param_tgt = 0.0f;
    FMOD_STUDIO_EVENTDESCRIPTION* play_desc =
        test_playback_pcm(system, evs, play_path, sizeof(play_path));
    bool has_param = test_parameters(
        system, evs, param_ev, sizeof(param_ev), param_name, sizeof(param_name),
        &param_tgt
    );
    test_channel_control(system, cpp_core, evs, play_desc);
    test_userdata_and_threads(
        system, play_desc, has_param ? param_ev : play_path,
        has_param ? param_name : nullptr, param_tgt
    );

    if (!env_str("FAUXMOD_SKIP_RELEASE")) {
        check(FMOD_Studio_System_UnloadAll(system) == FMOD_OK, "UnloadAll");
        check(FMOD_Studio_System_Release(system) == FMOD_OK, "Studio_System_Release");
    } else {
        puts("== skipping Studio release (FAUXMOD_SKIP_RELEASE)");
    }

    faux::RuntimeStats st = faux::GetRuntimeStats();
    printf(
        "== shim: guest_sdk=0x%08x threads=%d calls=%llu pcm=%llu bytes dropped=%llu\n",
        st.guest_sdk_version, st.guest_has_threads ? 1 : 0,
        static_cast<unsigned long long>(st.guest_calls),
        static_cast<unsigned long long>(st.pcm_bytes_out),
        static_cast<unsigned long long>(st.pcm_bytes_dropped)
    );
    fauxmod_stop();
    printf(
        "%s (%d failures)\n", g_failures ? "SHIM SMOKE FAILED" : "SHIM SMOKE PASSED",
        g_failures
    );
    return g_failures ? 1 : 0;
}
