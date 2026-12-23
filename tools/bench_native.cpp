/* bench_native.cpp - headless FMOD Studio benchmark against a native FMOD SDK.
 * SPDX-License-Identifier: MIT
 */
#include <fmod.h>
#include <fmod_dsp.h>
#include <fmod_studio.h>

#include "bench_common.hpp"

#include <algorithm>

namespace {

constexpr int kBlockFrames       = 1024;
constexpr unsigned int kCapChunk = 1024;

short g_pcm[kCapChunk * 2] {};
unsigned long long g_cap_frames = 0, g_cap_bytes = 0;
int g_failures = 0;

FMOD_RESULT F_CALL
cap_read(FMOD_DSP_STATE*, float* in, float* out, unsigned int len, int inch, int* outch)
{
    if (!in || !out) return FMOD_OK;
    if (in != out)
        memcpy(
            out, in, static_cast<size_t>(len) * static_cast<size_t>(inch) * sizeof(float)
        );
    if (inch <= 0 || !outch) return FMOD_OK;
    for (unsigned int off = 0; off < len; off += kCapChunk) {
        unsigned int n = std::min(len - off, kCapChunk);
        for (unsigned int i = 0; i < n; i++) {
            unsigned int base = (off + i) * static_cast<unsigned int>(inch);
            float l           = std::clamp(in[base], -1.0f, 1.0f);
            float r           = std::clamp(inch == 1 ? l : in[base + 1], -1.0f, 1.0f);
            g_pcm[i * 2]      = static_cast<short>(l * 32767.0f);
            g_pcm[i * 2 + 1]  = static_cast<short>(r * 32767.0f);
        }
        g_cap_bytes += static_cast<unsigned long long>(n) * 4u;
    }
    g_cap_frames += len;
    return FMOD_OK;
}

FMOD_STUDIO_SYSTEM* create_system(FMOD_SYSTEM** core_out, FMOD_RESULT* out_r)
{
    FMOD_STUDIO_SYSTEM* sys = nullptr;
    FMOD_SYSTEM* core       = nullptr;
    FMOD_RESULT r           = FMOD_Studio_System_Create(&sys, FMOD_VERSION);
    if (r != FMOD_OK || !sys) {
        *out_r = r;
        return nullptr;
    }
    if ((r = FMOD_Studio_System_GetCoreSystem(sys, &core)) != FMOD_OK) {
        *out_r = r;
        return sys;
    }
    FMOD_System_SetOutput(core, FMOD_OUTPUTTYPE_NOSOUND_NRT);
    FMOD_System_SetSoftwareFormat(core, 48000, FMOD_SPEAKERMODE_STEREO, 0);
    FMOD_System_SetDSPBufferSize(core, kBlockFrames, 4);
    r = FMOD_Studio_System_Initialize(
        sys, 128,
        static_cast<FMOD_STUDIO_INITFLAGS>(
            FMOD_STUDIO_INIT_SYNCHRONOUS_UPDATE | FMOD_STUDIO_INIT_LOAD_FROM_UPDATE
        ),
        static_cast<FMOD_INITFLAGS>(
            FMOD_INIT_MIX_FROM_UPDATE | FMOD_INIT_STREAM_FROM_UPDATE
        ),
        nullptr
    );
    if (r == FMOD_OK) {
        FMOD_DSP_DESCRIPTION desc {};
        desc.pluginsdkversion = FMOD_PLUGIN_SDK_VERSION;
        snprintf(desc.name, sizeof(desc.name), "native capture");
        desc.version = desc.numinputbuffers = desc.numoutputbuffers = 1;
        desc.read                                                   = cap_read;
        FMOD_DSP* dsp                                               = nullptr;
        FMOD_CHANNELGROUP* master                                   = nullptr;
        if (FMOD_System_CreateDSP(core, &desc, &dsp) == FMOD_OK &&
            FMOD_System_GetMasterChannelGroup(core, &master) == FMOD_OK) {
            FMOD_ChannelGroup_AddDSP(master, 0, dsp);
            FMOD_DSP_SetActive(dsp, 1);
        }
    }
    if (core_out) *core_out = core;
    *out_r = r;
    return sys;
}

void mixer_native(
    FMOD_STUDIO_SYSTEM* sys, FMOD_SYSTEM* core, FMOD_STUDIO_EVENTDESCRIPTION* desc,
    int blocks, ftest::Timing* idle, ftest::Timing* active, int* ch_beg, int* ch_end,
    int* pb_end
)
{
    FMOD_RESULT r = FMOD_Studio_EventDescription_LoadSampleData(desc);
    if (r != FMOD_OK) bench::fail(&g_failures, "EventDescription_LoadSampleData", r);
    if ((r = FMOD_Studio_System_FlushSampleLoading(sys)) != FMOD_OK)
        bench::fail(&g_failures, "flush before mixer", r);
    FMOD_STUDIO_EVENTINSTANCE* inst = nullptr;
    if ((r = FMOD_Studio_EventDescription_CreateInstance(desc, &inst)) != FMOD_OK ||
        !inst) {
        bench::fail(&g_failures, "CreateInstance", r);
        return;
    }

    idle->start();
    for (int i = 0; i < blocks; i++)
        if ((r = FMOD_Studio_System_Update(sys)) != FMOD_OK) {
            bench::fail(&g_failures, "update idle", r);
            break;
        }
    idle->stop();

    FMOD_Studio_EventInstance_Start(inst);
    FMOD_Studio_System_FlushCommands(sys);
    for (int i = 0; i < bench::kProbeBlocks; i++) FMOD_Studio_System_Update(sys);
    FMOD_System_GetChannelsPlaying(core, ch_beg, nullptr);

    active->start();
    for (int i = 0; i < blocks; i++)
        if ((r = FMOD_Studio_System_Update(sys)) != FMOD_OK) {
            bench::fail(&g_failures, "update active", r);
            break;
        }
    active->stop();

    FMOD_System_GetChannelsPlaying(core, ch_end, nullptr);
    FMOD_STUDIO_PLAYBACK_STATE st = FMOD_STUDIO_PLAYBACK_STOPPED;
    FMOD_Studio_EventInstance_GetPlaybackState(inst, &st);
    *pb_end = static_cast<int>(st);
    if (*ch_end <= 0)
        bench::fail(&g_failures, "no active voice at end of active window", *ch_end);
    if (st == FMOD_STUDIO_PLAYBACK_STOPPED)
        bench::fail(&g_failures, "looping instance stopped", *pb_end);

    FMOD_Studio_EventInstance_Stop(inst, FMOD_STUDIO_STOP_IMMEDIATE);
    FMOD_Studio_System_FlushCommands(sys);
    FMOD_Studio_EventInstance_Release(inst);
}

} // namespace

int main(int argc, char** argv)
{
    const char *banks = nullptr, *api_ev_arg = nullptr, *mix_ev_arg = nullptr;
    int reps = 3, blocks = 2000, api_n = 20000;
    for (int i = 1; i < argc; i++) {
        std::string_view a(argv[i]);
        if (a == "--banks" && i + 1 < argc) banks = argv[++i];
        else if (a == "--reps" && i + 1 < argc) reps = atoi(argv[++i]);
        else if (a == "--blocks" && i + 1 < argc) blocks = atoi(argv[++i]);
        else if (a == "--api-n" && i + 1 < argc) api_n = atoi(argv[++i]);
        else if (a == "--api-event" && i + 1 < argc) api_ev_arg = argv[++i];
        else if (a == "--mix-event" && i + 1 < argc) mix_ev_arg = argv[++i];
    }
    if (!banks || !banks[0]) {
        fprintf(
            stderr,
            "usage: %s --banks <dir> [--reps N] [--blocks N] [--api-n N] "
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

    auto* runs = static_cast<bench::LoadRun*>(
        calloc(static_cast<size_t>(reps), sizeof(bench::LoadRun))
    );
    for (int r = 0; r < reps; r++) {
        if (!runs[r].init(cat.len)) {
            bench::fail(&g_failures, "oom LoadRun", r);
            break;
        }
        FMOD_RESULT fr          = FMOD_OK;
        FMOD_STUDIO_SYSTEM* sys = create_system(nullptr, &fr);
        if (!sys || fr != FMOD_OK) {
            bench::fail(&g_failures, "create+init", fr);
            continue;
        }
        bench::load_all_banks(sys, banks, cat, &runs[r], &g_failures);
        FMOD_Studio_System_Release(sys);
    }

    FMOD_RESULT fr          = FMOD_OK;
    FMOD_SYSTEM* core       = nullptr;
    FMOD_STUDIO_SYSTEM* sys = create_system(&core, &fr);
    ftest::Timing idle {}, active {};
    bench::ApiResult api[3] {};
    int napi = 0, ch_beg = -1, ch_end = -1, pb_end = -1;
    char api_ev[512] {}, mix_ev[512] {};

    if (sys && fr == FMOD_OK) {
        ftest::PodVec<ftest::EventInfo> evs;
        if (bench::load_metadata_and_events(sys, banks, cat, evs, &g_failures)) {
            FMOD_STUDIO_BANK* ab = nullptr;
            const char* ap       = nullptr;
            if (bench::select_api_event(sys, evs, api_ev_arg, &ab, &ap, &g_failures)) {
                snprintf(api_ev, sizeof(api_ev), "%s", ap);
                bench::measure_api_cost(sys, ab, ap, api_n, api, &napi, &g_failures);
            }
            FMOD_STUDIO_EVENTDESCRIPTION* md = nullptr;
            auto step_fn = [&] { return FMOD_Studio_System_Update(sys) == FMOD_OK; };
            auto ch_fn   = [&] {
                int c = 0;
                return FMOD_System_GetChannelsPlaying(core, &c, nullptr) == FMOD_OK ? c
                                                                                      : -1;
            };
            if (bench::select_mix_event(
                    sys, evs, mix_ev_arg, step_fn, ch_fn, &md, mix_ev, sizeof(mix_ev),
                    &g_failures
                ))
                mixer_native(
                    sys, core, md, blocks, &idle, &active, &ch_beg, &ch_end, &pb_end
                );
        }
        FMOD_Studio_System_UnloadAll(sys);
        FMOD_Studio_System_Release(sys);
    } else {
        bench::fail(&g_failures, "main create+init", fr);
    }

    puts("{\n  \"backend\": \"native\",");
    printf(
        "  \"sdk_version\": \"0x%08x\",\n  \"module\": null,\n",
        static_cast<unsigned>(FMOD_VERSION)
    );
    bench::print_host_json();
    printf("  \"block_frames\": %d,\n", kBlockFrames);
    bench::print_json_field("banks_dir", banks);
    bench::print_json_field("api_event", api_ev[0] ? api_ev : nullptr);
    bench::print_json_field("mix_event", mix_ev[0] ? mix_ev : nullptr);
    bench::print_bank_runs_json(cat, runs, reps);
    bench::print_api_calls_json(api, napi);
    printf(
        "  \"mixer\": {\"blocks\": %d, \"idle\": {\"wall_ms\": %.3f, \"cpu_ms\": %.3f, "
        "\"cpu_ns_per_block\": %.1f}, \"active\": {\"wall_ms\": %.3f, \"cpu_ms\": %.3f, "
        "\"cpu_ns_per_block\": %.1f}, \"channels_playing_begin\": %d, "
        "\"channels_playing_end\": %d, "
        "\"playback_state_end\": %d, \"capture_frames\": %llu, \"capture_bytes\": "
        "%llu},\n"
        "  \"failures\": %d\n}\n",
        blocks, idle.wall_ms, idle.cpu_ms, blocks ? idle.cpu_ms * 1e6 / blocks : 0.0,
        active.wall_ms, active.cpu_ms, blocks ? active.cpu_ms * 1e6 / blocks : 0.0,
        ch_beg, ch_end, pb_end, g_cap_frames, g_cap_bytes, g_failures
    );

    for (int r = 0; r < reps; r++) runs[r].destroy();
    free(runs);
    return g_failures ? 1 : 0;
}
