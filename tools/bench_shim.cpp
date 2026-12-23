/* bench_shim.cpp - headless FMOD Studio benchmark through the fauxmod WAMR shim.
 * SPDX-License-Identifier: MIT
 */
#include <fmod_studio.h>

#include "../src/core/core_internal.hpp"
#include "bench_common.hpp"
#include "fauxmod_api.h"

#include <unistd.h>

namespace {

constexpr uint32_t kBlockFrames = 1024u;
constexpr uint32_t kFrameBytes  = 4u; /* 48 kHz stereo PCM16 */

int g_failures      = 0;
fauxmod_sink g_sink = {
    .name = "bench-count",
    .open = [](void*, int*, int*, int*, int, int) { return 0; },
    .close          = [](void*) {},
    .push           = [](void*, const void*, uint32_t bytes) { return bytes; },
    .queued_bytes   = [](void*) { return 0; },
    .user           = nullptr,
};

struct Session {
    FMOD_STUDIO_SYSTEM* sys = nullptr;
    FMOD_SYSTEM* core       = nullptr;
    uint32_t off            = 0;

    bool open(unsigned int ver, bool stop_bg_puller)
    {
        setenv("FAUXMOD_DSP_BUFFER", "1024", 1);
        FMOD_RESULT r = FMOD_Studio_System_Create(&sys, ver);
        if (r != FMOD_OK || !sys) {
            bench::fail(&g_failures, "Studio_System_Create", r);
            return false;
        }
#if FMOD_VERSION >= 0x00020000
        r = FMOD_Studio_System_GetCoreSystem(sys, &core);
#else
        r = FMOD_Studio_System_GetLowLevelSystem(sys, &core);
#endif
        if (r != FMOD_OK || !core) {
            bench::fail(&g_failures, "GetCoreSystem", r);
            return false;
        }
        FMOD_System_SetDSPBufferSize(core, kBlockFrames, 4);
        if ((r = FMOD_Studio_System_Initialize(
                 sys, 128, FMOD_STUDIO_INIT_NORMAL, FMOD_INIT_NORMAL, nullptr
             )) != FMOD_OK) {
            bench::fail(&g_failures, "Studio_System_Initialize", r);
            return false;
        }
        off = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sys));
        if (stop_bg_puller) faux::AudioStopPulling();
        return true;
    }

    void close()
    {
        if (!sys) return;
        FMOD_Studio_System_UnloadAll(sys);
        FMOD_Studio_System_Release(sys);
        sys  = nullptr;
        core = nullptr;
    }

    FMOD_RESULT raw_mix_block() const
    {
        faux::ApiScope scope;
        int32_t ur =
            faux::wire::Studio_System_Update(faux::GuestHandle<FMOD_STUDIO_SYSTEM>(off));
        if (ur != FMOD_OK) return static_cast<FMOD_RESULT>(ur);
        auto pcm = scope.alloc<uint8_t>(kBlockFrames * kFrameBytes);
        return pcm ? static_cast<FMOD_RESULT>(faux::wire::Driver_Mix(pcm, kBlockFrames))
                   : FMOD_ERR_MEMORY;
    }

    int channels() const
    {
        int ch = -1;
        return FMOD_System_GetChannelsPlaying(core, &ch, nullptr) == FMOD_OK ? ch : -1;
    }
};

bool prepare_inst(
    FMOD_STUDIO_SYSTEM* sys, FMOD_STUDIO_EVENTDESCRIPTION* desc,
    FMOD_STUDIO_EVENTINSTANCE** out
)
{
    FMOD_RESULT r = FMOD_Studio_EventDescription_LoadSampleData(desc);
    if (r != FMOD_OK) bench::fail(&g_failures, "EventDescription_LoadSampleData", r);
    if ((r = FMOD_Studio_System_FlushSampleLoading(sys)) != FMOD_OK)
        bench::fail(&g_failures, "flush sample loading", r);
    if ((r = FMOD_Studio_EventDescription_CreateInstance(desc, out)) != FMOD_OK ||
        !*out) {
        bench::fail(&g_failures, "CreateInstance", r);
        return false;
    }
    return true;
}

struct MixerRaw {
    ftest::Timing idle {}, active {};
    uint64_t idle_calls = 0, active_calls = 0, idle_pcm = 0, active_pcm = 0;
    int ch_beg = -1, ch_end = -1, pb_end = -1;
};

void mixer_raw(
    const Session& s, FMOD_STUDIO_EVENTDESCRIPTION* desc, int blocks, MixerRaw* m
)
{
    FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
    if (!prepare_inst(s.sys, desc, &inst)) return;

    uint64_t c0 = faux::GetRuntimeStats().guest_calls;
    m->idle.start();
    for (int i = 0; i < blocks; i++)
        if (FMOD_RESULT mr = s.raw_mix_block(); mr != FMOD_OK) {
            bench::fail(&g_failures, "raw mix idle", mr);
            break;
        }
    m->idle.stop();
    m->idle_calls = faux::GetRuntimeStats().guest_calls - c0;
    m->idle_pcm   = static_cast<uint64_t>(blocks) * kBlockFrames * kFrameBytes;

    FMOD_Studio_EventInstance_Start(inst);
    FMOD_Studio_System_FlushCommands(s.sys);
    for (int w = 0; w < bench::kProbeBlocks && s.raw_mix_block() == FMOD_OK; w++) {}
    m->ch_beg = s.channels();

    c0 = faux::GetRuntimeStats().guest_calls;
    m->active.start();
    for (int i = 0; i < blocks; i++)
        if (FMOD_RESULT mr = s.raw_mix_block(); mr != FMOD_OK) {
            bench::fail(&g_failures, "raw mix active", mr);
            break;
        }
    m->active.stop();
    m->active_calls = faux::GetRuntimeStats().guest_calls - c0;
    m->active_pcm   = static_cast<uint64_t>(blocks) * kBlockFrames * kFrameBytes;
    m->ch_end       = s.channels();

    FMOD_STUDIO_PLAYBACK_STATE st = FMOD_STUDIO_PLAYBACK_STOPPED;
    FMOD_Studio_EventInstance_GetPlaybackState(inst, &st);
    m->pb_end = static_cast<int>(st);
    if (m->ch_end <= 0)
        bench::fail(&g_failures, "no active guest voice at end", m->ch_end);
    if (st == FMOD_STUDIO_PLAYBACK_STOPPED)
        bench::fail(&g_failures, "looping instance stopped", m->pb_end);

    FMOD_Studio_EventInstance_Stop(inst, FMOD_STUDIO_STOP_IMMEDIATE);
    FMOD_Studio_System_FlushCommands(s.sys);
    FMOD_Studio_EventInstance_Release(inst);
}

struct MixerPaced {
    uint64_t blocks = 0, calls = 0, raw_pcm = 0;
    ftest::Timing paced {}, raw {};
    int ok = 0;
};

void mixer_paced(
    const Session& s, FMOD_STUDIO_EVENTDESCRIPTION* desc, int target_blocks, int sleep_us,
    MixerPaced* m
)
{
    FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
    if (!prepare_inst(s.sys, desc, &inst)) return;
    FMOD_Studio_EventInstance_Start(inst);
    FMOD_Studio_System_FlushCommands(s.sys);

    uint64_t f0 = faux::GetRuntimeStats().mixed_frames;
    while ((faux::GetRuntimeStats().mixed_frames - f0) <
           static_cast<uint64_t>(kBlockFrames) * 2u) {
        FMOD_Studio_System_Update(s.sys);
        faux::AudioDrainToSink();
        if (sleep_us > 0) usleep(static_cast<useconds_t>(sleep_us));
    }

    f0           = faux::GetRuntimeStats().mixed_frames;
    uint64_t got = 0;
    m->paced.start();
    do {
        if (FMOD_Studio_System_Update(s.sys) != FMOD_OK) {
            bench::fail(&g_failures, "paced update", 0);
            break;
        }
        faux::AudioDrainToSink();
        m->calls++;
        if (sleep_us > 0) usleep(static_cast<useconds_t>(sleep_us));
        got = faux::GetRuntimeStats().mixed_frames - f0;
    } while (got < static_cast<uint64_t>(target_blocks) * kBlockFrames);
    m->paced.stop();
    m->blocks = got / kBlockFrames;

    faux::AudioStopPulling();
    m->raw.start();
    for (uint64_t i = 0; i < m->blocks; i++)
        if (FMOD_RESULT mr = s.raw_mix_block(); mr != FMOD_OK) {
            bench::fail(&g_failures, "raw equal mix", mr);
            break;
        }
    m->raw.stop();
    m->raw_pcm = m->blocks * kBlockFrames * kFrameBytes;

    FMOD_Studio_EventInstance_Stop(inst, FMOD_STUDIO_STOP_IMMEDIATE);
    FMOD_Studio_System_FlushCommands(s.sys);
    FMOD_Studio_EventInstance_Release(inst);
    m->ok = 1;
}

} // namespace

int main(int argc, char** argv)
{
    const char *module = nullptr, *banks = nullptr, *section = "load",
               *label      = "wamr-unknown";
    const char *api_ev_arg = nullptr, *mix_ev_arg = nullptr;
    unsigned int ver = static_cast<unsigned int>(FMOD_VERSION);
    int reps = 3, blocks = 2000, api_n = 20000, paced_blocks = 256, sleep_us = 1000;

    for (int i = 1; i < argc; i++) {
        std::string_view a(argv[i]);
        if (a == "--module" && i + 1 < argc) module = argv[++i];
        else if (a == "--banks" && i + 1 < argc) banks = argv[++i];
        else if (a == "--version" && i + 1 < argc)
            ver = static_cast<unsigned int>(strtoul(argv[++i], nullptr, 0));
        else if (a == "--section" && i + 1 < argc) section = argv[++i];
        else if (a == "--label" && i + 1 < argc) label = argv[++i];
        else if (a == "--reps" && i + 1 < argc) reps = atoi(argv[++i]);
        else if (a == "--blocks" && i + 1 < argc) blocks = atoi(argv[++i]);
        else if (a == "--api-n" && i + 1 < argc) api_n = atoi(argv[++i]);
        else if (a == "--paced-blocks" && i + 1 < argc) paced_blocks = atoi(argv[++i]);
        else if (a == "--sleep-us" && i + 1 < argc) sleep_us = atoi(argv[++i]);
        else if (a == "--api-event" && i + 1 < argc) api_ev_arg = argv[++i];
        else if (a == "--mix-event" && i + 1 < argc) mix_ev_arg = argv[++i];
    }
    if (!module || !module[0] || !banks || !banks[0]) {
        fprintf(
            stderr,
            "usage: %s --module <wasm|aot> --banks <dir> [--section load|mix|paced] "
            "[--api-event <event:/...>] [--mix-event <event:/...>]\n",
            argv[0]
        );
        return 2;
    }

    ftest::PodVec<ftest::BankFile> cat;
    if (!ftest::discover_banks(banks, cat, false)) {
        bench::fail(&g_failures, "discover_banks", 0);
        return 1;
    }

    fauxmod_config cfg {};
    cfg.module_path = cfg.module_name = module;
    cfg.log                           = [](void*, int lv, const char* msg) {
        fprintf(stderr, "fauxmod[%d]: %s\n", lv, msg);
    };
    const char *lv = getenv("FAUXMOD_BENCH_LOG"), *root = getenv("BENCH_FS_ROOT");
    cfg.log_level       = lv ? atoi(lv) : 1;
    cfg.stack_size      = 512u * 1024u;
    cfg.exec_stack_size = 256u * 1024u;
    cfg.ring_bytes      = 64u * 1024u * 1024u;
    cfg.sink            = &g_sink;
    cfg.fs_root         = root ? root : "/";
    if (fauxmod_start(&cfg) != 0) {
        fprintf(stderr, "FAIL: shim start: %s\n", fauxmod_last_error());
        return 1;
    }

    char api_ev[512] {}, mix_ev[512] {};
    puts("{");
    if (strcmp(section, "load") == 0) {
        int nrep   = reps > 16 ? 16 : (reps < 1 ? 1 : reps);
        auto* runs = static_cast<bench::LoadRun*>(
            calloc(static_cast<size_t>(nrep), sizeof(bench::LoadRun))
        );
        for (int r = 0; r < nrep; r++) {
            Session s;
            if (!runs[r].init(cat.len) || !s.open(ver, true)) continue;
            bench::load_all_banks(s.sys, banks, cat, &runs[r], &g_failures);
            s.close();
        }
        bench::print_bank_runs_json(cat, runs, nrep);
        puts("  \"api_calls\": [],\n  \"mixer\": null,\n  \"paced\": null,");
        for (int r = 0; r < nrep; r++) runs[r].destroy();
        free(runs);
    } else if (strcmp(section, "mix") == 0) {
        bench::ApiResult api[3] {};
        int napi = 0;
        MixerRaw m {};
        Session s;
        if (s.open(ver, true)) {
            ftest::PodVec<ftest::EventInfo> evs;
            if (bench::load_metadata_and_events(s.sys, banks, cat, evs, &g_failures)) {
                FMOD_STUDIO_BANK* ab = nullptr;
                const char* ap       = nullptr;
                if (bench::select_api_event(
                        s.sys, evs, api_ev_arg, &ab, &ap, &g_failures
                    )) {
                    snprintf(api_ev, sizeof(api_ev), "%s", ap);
                    bench::measure_api_cost(
                        s.sys, ab, ap, api_n, api, &napi, &g_failures
                    );
                }
                FMOD_STUDIO_EVENTDESCRIPTION* md = nullptr;
                if (bench::select_mix_event(
                        s.sys, evs, mix_ev_arg,
                        [&] { return s.raw_mix_block() == FMOD_OK; },
                        [&] { return s.channels(); }, &md, mix_ev, sizeof(mix_ev),
                        &g_failures
                    ))
                    mixer_raw(s, md, blocks, &m);
            }
            s.close();
        }
        faux::RuntimeStats st = faux::GetRuntimeStats();
        puts("  \"bank_runs\": [],");
        bench::print_api_calls_json(api, napi);
        printf(
            "  \"mixer\": {\"blocks\": %d, \"idle\": {\"wall_ms\": %.3f, \"cpu_ms\": "
            "%.3f, "
            "\"cpu_ns_per_block\": %.1f, \"guest_calls\": %llu, \"pcm_bytes\": %llu}, "
            "\"active\": {\"wall_ms\": %.3f, \"cpu_ms\": %.3f, \"cpu_ns_per_block\": "
            "%.1f, "
            "\"guest_calls\": %llu, \"pcm_bytes\": %llu}, \"channels_playing_begin\": "
            "%d, "
            "\"channels_playing_end\": %d, \"playback_state_end\": %d, \"pcm_bytes\": "
            "%llu, "
            "\"pcm_bytes_dropped\": %llu},\n  \"paced\": null,\n",
            blocks, m.idle.wall_ms, m.idle.cpu_ms,
            blocks ? m.idle.cpu_ms * 1e6 / blocks : 0.0,
            static_cast<unsigned long long>(m.idle_calls),
            static_cast<unsigned long long>(m.idle_pcm), m.active.wall_ms,
            m.active.cpu_ms, blocks ? m.active.cpu_ms * 1e6 / blocks : 0.0,
            static_cast<unsigned long long>(m.active_calls),
            static_cast<unsigned long long>(m.active_pcm), m.ch_beg, m.ch_end, m.pb_end,
            static_cast<unsigned long long>(m.active_pcm),
            static_cast<unsigned long long>(st.pcm_bytes_dropped)
        );
    } else {
        if (!mix_ev_arg || !mix_ev_arg[0]) {
            Session probe;
            if (probe.open(ver, true)) {
                ftest::PodVec<ftest::EventInfo> evs;
                FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
                if (bench::load_metadata_and_events(
                        probe.sys, banks, cat, evs, &g_failures
                    ))
                    bench::select_mix_event(
                        probe.sys, evs, nullptr,
                        [&] { return probe.raw_mix_block() == FMOD_OK; },
                        [&] { return probe.channels(); }, &d, mix_ev, sizeof(mix_ev),
                        &g_failures
                    );
                probe.close();
            }
        } else {
            snprintf(mix_ev, sizeof(mix_ev), "%s", mix_ev_arg);
        }
        Session s;
        MixerPaced m {};
        if (mix_ev[0] && s.open(ver, false)) {
            ftest::PodVec<ftest::EventInfo> evs;
            FMOD_STUDIO_EVENTDESCRIPTION* d = nullptr;
            if (bench::load_metadata_and_events(s.sys, banks, cat, evs, &g_failures)) {
                if (FMOD_RESULT r = FMOD_Studio_System_GetEvent(s.sys, mix_ev, &d);
                    r == FMOD_OK && d)
                    mixer_paced(s, d, paced_blocks, sleep_us, &m);
                else bench::fail(&g_failures, "GetEvent(mix_event)", r);
            }
            s.close();
        }
        faux::RuntimeStats st = faux::GetRuntimeStats();
        printf(
            "  \"bank_runs\": [],\n  \"api_calls\": [],\n  \"mixer\": null,\n"
            "  \"paced\": {\"target_blocks\": %d, \"blocks\": %llu, "
            "\"wrapper_calls\": %llu, "
            "\"sleep_us\": %d, \"paced_wall_ms\": %.3f, \"paced_cpu_ms\": %.3f, "
            "\"paced_cpu_ns_per_block\": %.1f, \"paced_wall_ns_per_block\": %.1f, "
            "\"raw_equal_wall_ms\": %.3f, \"raw_equal_cpu_ms\": %.3f, "
            "\"raw_equal_cpu_ns_per_block\": %.1f, \"raw_equal_pcm\": %llu, "
            "\"pcm_bytes\": %llu, \"ok\": %d},\n",
            paced_blocks, static_cast<unsigned long long>(m.blocks),
            static_cast<unsigned long long>(m.calls), sleep_us, m.paced.wall_ms,
            m.paced.cpu_ms,
            m.blocks ? m.paced.cpu_ms * 1e6 / static_cast<double>(m.blocks) : 0.0,
            m.blocks ? m.paced.wall_ms * 1e6 / static_cast<double>(m.blocks) : 0.0,
            m.raw.wall_ms, m.raw.cpu_ms,
            m.blocks ? m.raw.cpu_ms * 1e6 / static_cast<double>(m.blocks) : 0.0,
            static_cast<unsigned long long>(m.raw_pcm),
            static_cast<unsigned long long>(st.pcm_bytes_out), m.ok
        );
    }

    bench::print_json_field("backend", label);
    bench::print_json_field("module", module);
    printf("  \"guest_version\": \"0x%08x\",\n", faux::GuestSdkVersion());
    bench::print_host_json();
    printf("  \"block_frames\": %u,\n", kBlockFrames);
    bench::print_json_field("banks_dir", banks);
    bench::print_json_field("api_event", api_ev[0] ? api_ev : nullptr);
    bench::print_json_field("mix_event", mix_ev[0] ? mix_ev : nullptr);
    bench::print_json_field("section", section);
    printf("  \"failures\": %d\n}\n", g_failures);

    fauxmod_stop();
    return g_failures ? 1 : 0;
}
