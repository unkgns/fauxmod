/* runtime.cpp - WAMR lifecycle, fixed-base memory copy, userdata & bank tables.
 * SPDX-License-Identifier: MIT
 */
#include "core_internal.hpp"

#include <assert.h>
#include <iterator>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#ifdef FAUXMOD_DIAG
#include <atomic>
#include <pthread.h>
#include <time.h>
#endif

#ifndef FAUXMOD_HORIZ
#include <dlfcn.h>
#endif

/* OS_ENABLE_HW_BOUND_CHECK lives in WAMR's platform_internal.h, which is not
 * visible here; check the build-level switch that controls it instead. */
#if !defined(WASM_DISABLE_HW_BOUND_CHECK) || WASM_DISABLE_HW_BOUND_CHECK == 0
#error "Single shared g_env across host threads requires WAMR_DISABLE_HW_BOUND_CHECK=1"
#endif

namespace faux {

namespace {

constexpr uint32_t kScratchTotalBytes = 16u * 1024u;
constexpr uint32_t kMaxSynthParams    = 4096; /* 12-bit index */

Mutex g_api_lock(true /* recursive */);
Mutex g_auto_lock(false);
Mutex g_err_lock(false);

fauxmod_config g_cfg {};
wasm_module_t g_module    = nullptr;
wasm_module_inst_t g_inst = nullptr;
/* Single exec_env shared by all host threads serialized under g_api_lock.
 * Safe because WAMR_DISABLE_HW_BOUND_CHECK=1 makes both AOT and interpreter
 * refresh exec_env thread handle & native_stack_boundary on every call, and
 * keeps all wasi-threads workers under one WAMR cluster. */
wasm_exec_env_t g_env         = nullptr;
uint8_t* g_module_bytes_owned = nullptr;

bool g_running            = false;
bool g_poisoned           = false;
bool g_runtime_owned      = false;
bool g_auto_tried         = false;
bool g_system_initialized = false;
bool g_atexit_registered  = false;
bool g_atexit_done        = false;
uint32_t g_dsp_lock_depth = 0;

uint32_t g_guest_sdk_version = 0x00011020u;
bool g_guest_threads         = false;
GuestHandle<FMOD_SYSTEM> g_core_system {};
GuestHandle<FMOD_STUDIO_SYSTEM> g_studio_system {};
uint32_t g_dsp_block_frames = 1024;
#ifdef FAUXMOD_DIAG
std::atomic<uint64_t> g_guest_calls { 0 };
#else
uint64_t g_guest_calls = 0;
#endif

/* Scratch bump region allocated inside fixed-base Guest heap */
GuestPtr<uint8_t> g_scratch_base {};
uint32_t g_scratch_cursor = 0;

/* Error & debug logging */
char g_last_error[512] {};
int g_error_count = 0;
void (*g_debug_cb)(
    uint32_t flags, const char* file, int line, const char* func, const char* message
) = nullptr;

char g_fs_root[1024] {};
uint32_t g_fs_root_len = 0;
bool g_fs_writable     = false;

int CfgLogLevel() { return g_cfg.log_level ? g_cfg.log_level : 2; }

/* Pre-resolved Guest wire function table (indexed by WireOpId) */
wasm_function_inst_t g_wire_fns[kWireOpCount] {};

bool ResolveWireExports()
{
    memset(g_wire_fns, 0, sizeof(g_wire_fns));

    for (uint16_t i = 0; i < kWireOpCount; i++) {
        const wire::WireOpMeta& meta = wire::kWireOpMeta[i];
        wasm_function_inst_t fn      = wasm_runtime_lookup_function(g_inst, meta.sym);
        if (!fn) {
            Log(kLogError, "guest module missing wire export '%s'", meta.sym);
            SetLastError("missing guest export %s", meta.sym);
            return false;
        }

        uint32_t got_params  = wasm_func_get_param_count(fn, g_inst);
        uint32_t got_results = wasm_func_get_result_count(fn, g_inst);
        if (got_params != meta.nparams || got_results != meta.nresults) {
            Log(kLogError, "%s: signature mismatch (got %u->%u, expected %u->%u)",
                meta.sym, got_params, got_results, meta.nparams, meta.nresults);
            SetLastError("%s: wire signature mismatch", meta.sym);
            return false;
        }

        if (got_params > 0) {
            wasm_valkind_t got_types[kWireMaxArgs] {};
            wasm_func_get_param_types(fn, g_inst, got_types);
            for (uint32_t p = 0; p < got_params; p++) {
                if (got_types[p] != meta.param_types[p]) {
                    Log(kLogError, "%s: param %u kind mismatch (got %u, expected %u)",
                        meta.sym, p, got_types[p], meta.param_types[p]);
                    SetLastError("%s: wire param type mismatch", meta.sym);
                    return false;
                }
            }
        }

        g_wire_fns[i] = fn;
    }
    return true;
}

bool CallGuestInit()
{
    const char* name        = "_initialize";
    wasm_function_inst_t fn = wasm_runtime_lookup_function(g_inst, name);
    if (!fn) {
        name = "__wasm_call_ctors";
        fn   = wasm_runtime_lookup_function(g_inst, name);
    }
    if (!fn) return true;

    wasm_exec_env_t env = g_env;
    if (!env) {
        SetLastError("no exec env for %s", name);
        return false;
    }

    if (!wasm_runtime_call_wasm_a(env, fn, 0, nullptr, 0, nullptr)) {
        const char* ex = wasm_runtime_get_exception(g_inst);
        Log(kLogError, "guest %s trapped: %s", name, ex ? ex : "(no message)");
        SetLastError("guest trap in %s: %s", name, ex ? ex : "?");
        wasm_runtime_clear_exception(g_inst);
        g_poisoned = true;
        return false;
    }
    return true;
}

void* ValidatedGuestPtr(wasm_module_inst_t inst, uint32_t off, uint32_t bytes)
{
    if (!inst || off == 0 || bytes == 0) return nullptr;
    if (wasm_runtime_validate_app_addr(inst, off, bytes)) {
        return wasm_runtime_addr_app_to_native(inst, off);
    }
    wasm_runtime_clear_exception(inst);
    Log(kLogWarn, "guest access out of bounds: off=%u size=%u", off, bytes);
    return nullptr;
}

/* Tiny exception-free dynamic array for trivially copyable internal tables */
template <typename T>
    requires std::is_trivially_copyable_v<T>
struct PodVec {
    T* data      = nullptr;
    uint32_t len = 0;
    uint32_t cap = 0;

    T* begin() { return data; }
    T* end() { return data + len; }
    const T* begin() const { return data; }
    const T* end() const { return data + len; }
    bool empty() const { return len == 0; }
    uint32_t size() const { return len; }
    T& operator[](uint32_t i) { return data[i]; }
    const T& operator[](uint32_t i) const { return data[i]; }

    bool push_back(const T& val, uint32_t init_cap = 16u)
    {
        if (len == cap) {
            uint32_t ncap = cap == 0 ? init_cap : cap * 2u;
            auto* nd      = static_cast<T*>(realloc(data, ncap * sizeof(T)));
            if (!nd) return false;
            data = nd;
            cap  = ncap;
        }
        data[len++] = val;
        return true;
    }

    void swap_erase(uint32_t idx) { data[idx] = data[--len]; }

    void reset()
    {
        free(data);
        *this = {};
    }
};

/* ------------------------------------------------------------------ */
/* Interned Host string pool (for FMOD_STUDIO_PARAMETER_DESCRIPTION)  */
/* ------------------------------------------------------------------ */
PodVec<char*> g_interned_strs {};

void ResetInternedStrings()
{
    for (char* s : g_interned_strs) free(s);
    g_interned_strs.reset();
}

/* ------------------------------------------------------------------ */
/* Generation-counted UserData Slot Table (up to 65534 active slots)  */
/* ------------------------------------------------------------------ */
struct UserDataTable {
    struct Slot {
        void* host_ptr;
        uint16_t gen;
        uint16_t next_free; /* 0 == empty; slot 0 is unused sentinel */
        bool in_use;
    };

    Slot* slots        = nullptr;
    uint32_t cap       = 0;
    uint16_t free_head = 0;

    Slot* find(UserDataToken tok)
    {
        auto [idx, gen] = tok;
        if (idx == 0 || idx >= cap) return nullptr;
        Slot& s = slots[idx];
        return (s.in_use && s.gen == gen) ? &s : nullptr;
    }

    bool grow()
    {
        if (free_head != 0) return true;
        if (cap >= 65535u) return false;

        uint32_t new_cap = cap == 0 ? 1024u : cap * 2u;
        if (new_cap > 65535u) new_cap = 65535u;
        auto* ns = static_cast<Slot*>(realloc(slots, new_cap * sizeof(Slot)));
        if (!ns) return false;

        uint32_t start = cap == 0 ? 1u : cap;
        if (cap == 0) ns[0] = {};
        for (uint32_t i = new_cap - 1; i >= start; i--) {
            ns[i]     = { nullptr, 1, free_head, false };
            free_head = static_cast<uint16_t>(i);
            if (i == start) break;
        }
        slots = ns;
        cap   = new_cap;
        return free_head != 0;
    }

    UserDataToken alloc(void* host_ptr)
    {
        if (!grow()) return { 0, 0 };
        uint16_t idx = free_head;
        Slot& s      = slots[idx];
        free_head    = s.next_free;
        s            = { host_ptr, s.gen, 0, true };
        return { idx, s.gen };
    }

    void* lookup(UserDataToken tok)
    {
        Slot* s = find(tok);
        return s ? s->host_ptr : nullptr;
    }

    bool update(UserDataToken tok, void* host_ptr)
    {
        Slot* s = find(tok);
        if (!s) return false;
        s->host_ptr = host_ptr;
        return true;
    }

    void release(UserDataToken tok)
    {
        Slot* s = find(tok);
        if (!s) return;
        uint16_t next_gen = static_cast<uint16_t>(s->gen + 1u);
        if (next_gen == 0) next_gen = 1;
        *s        = { nullptr, next_gen, free_head, false };
        free_head = tok.idx;
    }

    void reset()
    {
        free(slots);
        *this = {};
    }
};

UserDataTable g_ud_table {};

/* Host-side fallback userdata map for Bus (no native Guest userdata API) */
struct AuxUdEntry {
    GuestHandle<FMOD_STUDIO_BUS> bus;
    void* host_ptr;
};
PodVec<AuxUdEntry> g_aux_ud {};

/* ------------------------------------------------------------------ */
/* Bank LOAD_MEMORY_POINT Guest heap buffer ownership table           */
/* ------------------------------------------------------------------ */
struct BankMemEntry {
    GuestHandle<FMOD_STUDIO_BANK> bank;
    GuestPtr<uint8_t> buf;
};
PodVec<BankMemEntry> g_bank_mem {};

/* ------------------------------------------------------------------ */
/* Synthetic ParameterInstance table (any 1.10 Host, either Guest)    */
/* ------------------------------------------------------------------ */
struct SynthParamToken {
    static constexpr uint32_t kHighBit  = 0x80000000u;
    static constexpr uint32_t kSlotMask = 0x0fffu;
    static constexpr uint32_t kGenMask  = 0x7fffu;

    uint16_t slot;
    uint16_t gen;

    FMOD_STUDIO_PARAMETERINSTANCE* to_host() const
    {
        uint32_t raw = kHighBit | (static_cast<uint32_t>(gen) << 12) | slot;
        return reinterpret_cast<FMOD_STUDIO_PARAMETERINSTANCE*>(
            static_cast<uintptr_t>(raw)
        );
    }

    static bool from_host(const FMOD_STUDIO_PARAMETERINSTANCE* p, SynthParamToken& out)
    {
        uintptr_t v = reinterpret_cast<uintptr_t>(p);
        if (v < kHighBit || v > 0xffffffffu) return false;
        uint32_t raw = static_cast<uint32_t>(v);
        out          = {
            static_cast<uint16_t>(raw & kSlotMask),
            static_cast<uint16_t>((raw >> 12) & kGenMask),
        };
        return true;
    }
};

struct SynthSlot {
    SynthParamEntry entry;
    uint16_t gen;
    bool used;
};
SynthSlot g_synth_params[kMaxSynthParams] {};
uint32_t g_synth_cursor = 0;

void ResetSynthParams()
{
    for (auto& s : g_synth_params) s = {};
    g_synth_cursor = 0;
}

/* ------------------------------------------------------------------ */
/* "fauxmod" WAMR native imports                                      */
/* ------------------------------------------------------------------ */

void WasmImportLog(wasm_exec_env_t env, uint32_t ptr, uint32_t len)
{
    if (len == 0) return;
    if (len > 1023) len = 1023;
    wasm_module_inst_t inst = env ? wasm_runtime_get_module_inst(env) : g_inst;
    auto* msg               = static_cast<const char*>(ValidatedGuestPtr(inst, ptr, len));
    if (!msg) return;
    Log(kLogInfo, "guest: %.*s", static_cast<int>(len), msg);
}

double WasmImportNowMs(wasm_exec_env_t env)
{
    UNUSED(env);
    return NowMs();
}

void WasmImportUnsupported(wasm_exec_env_t env, uint32_t tag)
{
    UNUSED(env);
    Log(kLogError, "guest reached unsupported Emscripten facility (tag %u)", tag);
    SetLastError("emscripten-only facility reached (tag %u)", tag);
}

void WasmImportSleepMs(wasm_exec_env_t env, uint32_t ms)
{
    UNUSED(env);
    if (ms > 1000) ms = 1000;
    SleepMs(ms == 0 ? 1 : ms);
}

int32_t WasmImportAudioWait(wasm_exec_env_t env, uint32_t max_frames)
{
    UNUSED(env);
    return AudioWaitForDemand(max_frames);
}

int32_t WasmImportAudioSubmit(wasm_exec_env_t env, uint32_t pcm_off, uint32_t bytes)
{
    if (bytes == 0) return 0;
    wasm_module_inst_t inst = env ? wasm_runtime_get_module_inst(env) : g_inst;
    const void* pcm         = ValidatedGuestPtr(inst, pcm_off, bytes);
    if (!pcm) return 0;
    return static_cast<int32_t>(AudioPushPcm(pcm, bytes));
}

NativeSymbol g_fauxmod_imports[] = {
    { "fauxmod_log",          reinterpret_cast<void*>(WasmImportLog),         "(ii)",  nullptr },
    { "fauxmod_now_ms",       reinterpret_cast<void*>(WasmImportNowMs),       "()F",   nullptr },
    { "fauxmod_unsupported",  reinterpret_cast<void*>(WasmImportUnsupported), "(i)",
     nullptr                                                                                   },
    { "fauxmod_sleep_ms",     reinterpret_cast<void*>(WasmImportSleepMs),     "(i)",   nullptr },
    { "fauxmod_audio_wait",   reinterpret_cast<void*>(WasmImportAudioWait),   "(i)i",
     nullptr                                                                                   },
    { "fauxmod_audio_submit", reinterpret_cast<void*>(WasmImportAudioSubmit), "(ii)i",
     nullptr                                                                                   },
};

int LoadModuleImage(const fauxmod_config* cfg)
{
    char err[512] {};
    uint8_t* bytes = nullptr;
    uint32_t len   = 0;
    bool owned     = false;

    if (cfg->module_bytes && cfg->module_bytes_len) {
        bytes = const_cast<uint8_t*>(static_cast<const uint8_t*>(cfg->module_bytes));
        len   = cfg->module_bytes_len;
    } else if (cfg->module_path) {
        void* raw = nullptr;
        if (ReadHostFileAll(cfg->module_path, &raw, &len) != 0) {
            SetLastError("cannot read module '%s'", cfg->module_path);
            return -1;
        }
        bytes = static_cast<uint8_t*>(raw);
        owned = true;
    } else {
        SetLastError("no module image supplied");
        return -1;
    }

    g_module = wasm_runtime_load(bytes, len, err, sizeof(err));
    if (!g_module) {
        if (owned) free(bytes);
        SetLastError("module load failed: %s", err);
        Log(kLogError, "module load failed: %s", err);
        return -1;
    }
    if (owned) g_module_bytes_owned = bytes;
    return 0;
}

void AtExitFinalize()
{
    if (g_atexit_done) return;
    g_atexit_done = true;
    AudioStopPulling();
    if (g_running) {
        AudioDrainToSink();
        AudioCloseSink();
    }
}

} // namespace

/* ------------------------------------------------------------------ */
/* Core internal helpers                                              */
/* ------------------------------------------------------------------ */

void Log(int level, const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (level <= CfgLogLevel()) {
        if (g_cfg.log) g_cfg.log(g_cfg.log_user, level, buf);
        else fprintf(level <= kLogError ? stderr : stdout, "fauxmod: %s\n", buf);
    }
    if (g_debug_cb && level <= CfgLogLevel()) {
        g_debug_cb(static_cast<uint32_t>(level), "fauxmod", 0, "shim", buf);
    }
}

void SetLastError(const char* fmt, ...)
{
    LockGuard lk(g_err_lock);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_error, sizeof(g_last_error), fmt, ap);
    va_end(ap);
    g_error_count++;
}

const char* GetLastError() { return g_last_error; }
int GetErrorCount() { return g_error_count; }

FMOD_RESULT Reject(const char* func, const char* what)
{
    Log(kLogError, "%s: unsupported across wasm boundary (%s) -> FMOD_ERR_UNSUPPORTED",
        func, what);
    SetLastError("%s: unsupported (%s)", func, what);
    return FMOD_ERR_UNSUPPORTED;
}

void SetDebugCallback(void* cb, uint32_t flags, int mode)
{
    UNUSED(flags, mode);
    g_debug_cb =
        reinterpret_cast<void (*)(uint32_t, const char*, int, const char*, const char*)>(
            cb
        );
}

RuntimeStats GetRuntimeStats()
{
    return {
#ifdef FAUXMOD_DIAG
        .guest_calls        = g_guest_calls.load(std::memory_order_relaxed),
#else
        .guest_calls        = g_guest_calls,
#endif
        .pcm_bytes_out      = AudioPcmBytesOut(),
        .pcm_bytes_dropped  = AudioPcmBytesDropped(),
        .mixed_frames       = AudioMixedFrames(),
        .guest_sdk_version  = g_guest_sdk_version,
        .guest_has_threads  = g_guest_threads,
        .system_initialized = g_system_initialized,
    };
}

uint32_t GuestSdkVersion() { return g_guest_sdk_version; }
bool GuestHasThreads() { return g_guest_threads; }
bool IsRuntimeActive() { return g_running && !g_poisoned; }

void RecordCoreSystem(GuestHandle<FMOD_SYSTEM> core) { g_core_system = core; }
void RecordStudioSystem(GuestHandle<FMOD_STUDIO_SYSTEM> studio)
{
    g_studio_system = studio;
}
GuestHandle<FMOD_SYSTEM> CurrentCoreSystem() { return g_core_system; }
GuestHandle<FMOD_STUDIO_SYSTEM> CurrentStudioSystem() { return g_studio_system; }

const char* FsRoot() { return g_fs_root; }
uint32_t FsRootLen() { return g_fs_root_len; }
bool FsWritable() { return g_fs_writable; }

/* ------------------------------------------------------------------ */
/* Boundary primitives (declared in boundary.hpp)                     */
/* ------------------------------------------------------------------ */

void AcquireApiLock() { g_api_lock.lock(); }
bool TryAcquireApiLock() { return g_api_lock.try_lock(); }
void ReleaseApiLock() { g_api_lock.unlock(); }
bool IsApiLockHeld() { return g_api_lock.is_held_by_current_thread(); }

namespace {

bool RequireApiLock(const char* where)
{
    if (IsApiLockHeld()) return true;
    Log(kLogError, "%s called without holding g_api_lock", where);
    SetLastError("%s called without holding g_api_lock", where);
    assert(false && "fauxmod guest boundary accessed without g_api_lock");
    return false;
}

} // namespace

void OnDspLockAcquired()
{
    if (RequireApiLock("OnDspLockAcquired")) {
        g_dsp_lock_depth++;
    }
}

bool OnDspLockReleased()
{
    if (!RequireApiLock("OnDspLockReleased")) return false;
    if (g_dsp_lock_depth == 0) return false;
    g_dsp_lock_depth--;
    return true;
}

void ReleaseDspLockHold()
{
    if (!IsApiLockHeld()) return;
    while (g_dsp_lock_depth > 0) {
        g_dsp_lock_depth--;
        ReleaseApiLock();
    }
}

bool GuestWriteBytes(uint32_t dst_off, const void* src, uint32_t bytes)
{
    if (!src || bytes == 0) return false;
    void* dst = ValidatedGuestPtr(g_inst, dst_off, bytes);
    if (!dst) return false;
    memcpy(dst, src, bytes);
    return true;
}

bool GuestReadBytes(void* dst, uint32_t src_off, uint32_t bytes)
{
    if (!dst || bytes == 0) return false;
    const void* src = ValidatedGuestPtr(g_inst, src_off, bytes);
    if (!src) return false;
    memcpy(dst, src, bytes);
    return true;
}

bool GuestZeroBytes(uint32_t dst_off, uint32_t bytes)
{
    if (bytes == 0) return true;
    void* dst = ValidatedGuestPtr(g_inst, dst_off, bytes);
    if (!dst) return false;
    memset(dst, 0, bytes);
    return true;
}

bool GuestReadCStr(uint32_t src_off, char* dst, size_t cap)
{
    if (!dst || cap == 0) return false;
    dst[0] = '\0';
    if (!g_inst || src_off == 0) return false;
    if (!wasm_runtime_validate_app_str_addr(g_inst, src_off)) {
        wasm_runtime_clear_exception(g_inst);
        Log(kLogWarn, "guest string out of bounds: off=%u", src_off);
        return false;
    }
    const char* s =
        static_cast<const char*>(wasm_runtime_addr_app_to_native(g_inst, src_off));
    if (!s) return false;
    snprintf(dst, cap, "%s", s);
    return true;
}

const char* InternGuestString(uint32_t src_off)
{
    char tmp[256] {};
    if (!GuestReadCStr(src_off, tmp, sizeof(tmp))) return "";
    std::string_view sv(tmp);
    for (char* s : g_interned_strs) {
        if (s == sv) return s;
    }
    char* copy = static_cast<char*>(malloc(sv.size() + 1));
    if (!copy) return "";
    memcpy(copy, sv.data(), sv.size() + 1);
    if (!g_interned_strs.push_back(copy, 64u)) {
        free(copy);
        return "";
    }
    return copy;
}

uint32_t ScratchGetCursor() { return g_scratch_cursor; }
void ScratchSetCursor(uint32_t cursor)
{
    if (!RequireApiLock("ScratchSetCursor")) return;
    g_scratch_cursor = cursor;
}

GuestPtr<uint8_t> ScratchBumpAlloc(uint32_t bytes, bool& from_heap)
{
    from_heap = false;
    if (!RequireApiLock("ScratchBumpAlloc")) return GuestPtr<uint8_t> {};
    if (!g_inst) return GuestPtr<uint8_t> {};
    if (bytes == 0) bytes = 8;
    uint32_t aligned = (bytes + 7u) & ~7u;
    if (g_scratch_base && g_scratch_cursor + aligned <= kScratchTotalBytes) {
        GuestPtr<uint8_t> p = g_scratch_base.at(g_scratch_cursor);
        g_scratch_cursor   += aligned;
        return p;
    }
    from_heap = true;
    return GuestHeapAlloc(aligned);
}

void ScratchHeapFree(GuestPtr<uint8_t> ptr) { GuestHeapFree(ptr); }

GuestPtr<uint8_t> GuestHeapAlloc(uint32_t bytes)
{
    if (!RequireApiLock("GuestHeapAlloc")) return GuestPtr<uint8_t> {};
    if (!g_inst) return GuestPtr<uint8_t> {};
    if (bytes == 0) bytes = 8;
    void* native = nullptr;
    uint64_t off = wasm_runtime_module_malloc(g_inst, bytes, &native);
    if (off == 0 || !native) {
        SetLastError("guest heap allocation of %u bytes failed", bytes);
        return GuestPtr<uint8_t> {};
    }
    memset(native, 0, bytes);
    return GuestPtr<uint8_t>(static_cast<uint32_t>(off));
}

void GuestHeapFree(GuestPtr<uint8_t> ptr)
{
    if (!RequireApiLock("GuestHeapFree")) return;
    if (ptr && g_inst && !g_poisoned) {
        wasm_runtime_module_free(g_inst, ptr.raw());
    }
}

int CallGuestRaw(WireOpId op, wasm_val_t* args, uint32_t nargs, int32_t* ret)
{
    uint16_t idx                 = static_cast<uint16_t>(op);
    const wire::WireOpMeta& meta = wire::kWireOpMeta[idx];

    if (ret) *ret = FMOD_ERR_INTERNAL;
    if (!RequireApiLock(meta.sym)) return -1;
    if (!g_running || !g_inst) {
        SetLastError("shim not running (%s)", meta.sym);
        return -1;
    }
    if (g_poisoned) {
        SetLastError("guest instance unusable after trap (%s)", meta.sym);
        return -1;
    }

    wasm_exec_env_t env = g_env;
    if (!env) {
        SetLastError("no exec env for calling thread (%s)", meta.sym);
        return -1;
    }

    wasm_function_inst_t fn = g_wire_fns[idx];
    if (!fn) {
        SetLastError("missing guest export %s", meta.sym);
        return -1;
    }

    wasm_val_t result[1] = { ToWasmVal(int32_t { 0 }) };
#ifdef FAUXMOD_DIAG
    g_guest_calls.fetch_add(1ull, std::memory_order_relaxed);
#else
    g_guest_calls++;
#endif

    if (!wasm_runtime_call_wasm_a(env, fn, meta.nresults, result, nargs, args)) {
        char exbuf[256] {};
        const char* ex = wasm_runtime_get_exception(g_inst);
        if (ex) snprintf(exbuf, sizeof(exbuf), "%s", ex);
        Log(kLogError, "guest call %s trapped: %s", meta.sym,
            exbuf[0] ? exbuf : "(no message)");
        SetLastError("guest trap in %s: %s", meta.sym, exbuf[0] ? exbuf : "?");
        wasm_runtime_clear_exception(g_inst);
        g_poisoned = true;
        return -1;
    }

    if (ret) *ret = meta.nresults ? result[0].of.i32 : FMOD_OK;
    return 0;
}

static bool IsRegularFile(const char* path)
{
    struct stat st {};
    return path && path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

#ifndef FAUXMOD_HORIZ
static bool ExtractDirName(const char* filepath, char* out, size_t cap)
{
    if (!filepath || !filepath[0]) return false;
    std::string_view path(filepath);
    size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) return false;
    size_t len = slash == 0 ? 1u : slash;
    if (len >= cap) return false;
    memcpy(out, path.data(), len);
    out[len] = '\0';
    return true;
}
#endif

static bool DiscoverDefaultModule(char* out, size_t cap)
{
    static const char* const kNames[] = {
        "fmod.faux.aot",      "fmod.faux.wasm",
#if FMOD_VERSION < 0x00020000
        "fmod110s.faux.aot",  "fmod110.faux.aot",   "fmod110.faux.wasm",
        "fmod204st.faux.aot", "fmod203st.faux.aot", "fmod204t.faux.aot",
        "fmod203t.faux.aot",  "fmod204s.faux.aot",  "fmod203s.faux.aot",
        "fmod202s.faux.aot",  "fmod204t.faux.wasm", "fmod203t.faux.wasm",
        "fmod202.faux.wasm",
#else
        "fmod204st.faux.aot", "fmod203st.faux.aot", "fmod204t.faux.aot",
        "fmod203t.faux.aot",  "fmod204s.faux.aot",  "fmod203s.faux.aot",
        "fmod202s.faux.aot",  "fmod204.faux.aot",   "fmod203.faux.aot",
        "fmod202.faux.aot",   "fmod110s.faux.aot",  "fmod110.faux.aot",
        "fmod204t.faux.wasm", "fmod203t.faux.wasm", "fmod204s.faux.wasm",
        "fmod203s.faux.wasm", "fmod204.faux.wasm",  "fmod203.faux.wasm",
        "fmod202.faux.wasm",  "fmod110.faux.wasm",
#endif
    };

    char dirs[4][1024] {};
    int ndirs = 0;

    auto push_dir = [&](const char* d) {
        if (!d || !d[0] || ndirs >= 4) return;
        size_t len = strlen(d);
        if (len >= sizeof(dirs[ndirs])) return;
        for (int i = 0; i < ndirs; i++) {
            if (strcmp(dirs[i], d) == 0) return;
        }
        memcpy(dirs[ndirs], d, len + 1);
        ndirs++;
    };

    push_dir(".");

#ifndef FAUXMOD_HORIZ
    {
        Dl_info dli {};
        char dso_dir[1024] {};
        if (dladdr(reinterpret_cast<const void*>(&EnsureAutoStarted), &dli) != 0 &&
            ExtractDirName(dli.dli_fname, dso_dir, sizeof(dso_dir))) {
            push_dir(dso_dir);
        }
    }
    {
        char exe_path[1024] {};
        char exe_dir[1024] {};
        ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
        if (n > 0) {
            exe_path[n] = '\0';
            if (ExtractDirName(exe_path, exe_dir, sizeof(exe_dir))) push_dir(exe_dir);
        }
    }
#else
    push_dir("romfs:/");
#endif

    for (int d = 0; d < ndirs; d++) {
        std::string_view dir(dirs[d]);
        for (const char* name : kNames) {
            int n;
            if (dir == ".") {
                n = snprintf(out, cap, "%s", name);
            } else if (dir.ends_with('/')) {
                n = snprintf(out, cap, "%s%s", dirs[d], name);
            } else {
                n = snprintf(out, cap, "%s/%s", dirs[d], name);
            }
            if (n > 0 && static_cast<size_t>(n) < cap && IsRegularFile(out)) {
                return true;
            }
        }
    }
    return false;
}

int EnsureAutoStarted()
{
    if (g_running) return 0;
    LockGuard lk(g_auto_lock);
    if (g_running) return 0;
    if (g_auto_tried) return -1;

    char discovered[1024] {};
    const char* mod = getenv("FAUXMOD_MODULE");
    bool from_env   = (mod && mod[0]);

    if (!from_env) {
        if (!DiscoverDefaultModule(discovered, sizeof(discovered))) {
            Log(kLogError,
                "shim not started: FAUXMOD_MODULE is unset and no default "
                "fmod.{aot,wasm} module found");
            SetLastError(
                "no FMOD guest module found (set FAUXMOD_MODULE or place "
                "fmod.aot in CWD)"
            );
            g_auto_tried = true;
            return -1;
        }
        mod = discovered;
    }

    const char* fsroot = getenv("FAUXMOD_FS_ROOT");
    fauxmod_config cfg {};
    cfg.module_path     = mod;
    cfg.module_name     = mod;
    cfg.stack_size      = 512u * 1024u;
    cfg.exec_stack_size = 256u * 1024u;
    cfg.fs_root         = (fsroot && fsroot[0]) ? fsroot : nullptr;
    cfg.log_level       = 2;

    Log(kLogInfo, "auto-start: loading '%s'%s (fs root '%s')", mod,
        from_env ? "" : " (discovered)", cfg.fs_root ? cfg.fs_root : "-");

    int rc       = fauxmod_start(&cfg) == 0 ? 0 : -1;
    g_auto_tried = true;
    return rc;
}

/* ------------------------------------------------------------------ */
/* Driver setup & audio activation                                    */
/* ------------------------------------------------------------------ */

static int ChannelsForSpeakerMode(int32_t mode)
{
    switch (mode) {
    case FMOD_SPEAKERMODE_MONO:          return 1;
    case FMOD_SPEAKERMODE_QUAD:          return 4;
    case FMOD_SPEAKERMODE_SURROUND:      return 5;
    case FMOD_SPEAKERMODE_5POINT1:       return 6;
    case FMOD_SPEAKERMODE_7POINT1:       return 8;
    case FMOD_SPEAKERMODE_7POINT1POINT4: return 12;
    default:                             return 2;
    }
}

FMOD_RESULT PrepareGuestDriver(GuestHandle<FMOD_SYSTEM> core)
{
    ApiScope scope;
    int rate     = 48000;
    int channels = 2;
    int wire_fmt = FAUX_WIRE_PCM16;

    auto p_rate = scope.alloc<int32_t>();
    auto p_mode = scope.alloc<int32_t>();
    auto p_raw  = scope.alloc<int32_t>();
    if (p_rate && p_mode && p_raw) {
        if (wire::System_GetSoftwareFormat(core, p_rate, p_mode, p_raw) == FMOD_OK) {
            int32_t qr = ReadVal(p_rate);
            int32_t qm = ReadVal(p_mode);
            if (qr >= 8000 && qr <= 192000) rate = qr;
            if (qm != FMOD_SPEAKERMODE_DEFAULT && qm != FMOD_SPEAKERMODE_RAW) {
                channels = ChannelsForSpeakerMode(qm);
            }
        }
    }

    int dsp_buf         = g_guest_threads ? 1024 : 512;
    const char* env_dsp = getenv("FAUXMOD_DSP_BUFFER");
    if (env_dsp && env_dsp[0]) {
        int v = atoi(env_dsp);
        if (v >= 64 && v <= 8192) dsp_buf = v;
    }

    if (AudioOpenSink(&rate, &channels, &wire_fmt, dsp_buf, 4) != 0) {
        return FMOD_ERR_OUTPUT_INIT;
    }

    int32_t pr = wire::Driver_Prepare(
        core,
        static_cast<int32_t>(rate),
        static_cast<int32_t>(channels),
        static_cast<int32_t>(wire_fmt),
        static_cast<uint32_t>(dsp_buf),
        static_cast<int32_t>(4)
    );
    if (pr != FMOD_OK) {
        AudioCloseSink();
        return static_cast<FMOD_RESULT>(pr);
    }
    g_dsp_block_frames = static_cast<uint32_t>(dsp_buf);
    return FMOD_OK;
}

void ActivateSystemAudio(GuestHandle<FMOD_SYSTEM> core)
{
    {
        ApiScope scope;
        auto p_len = scope.alloc<uint32_t>();
        auto p_num = scope.alloc<int32_t>();
        if (p_len && p_num &&
            wire::System_GetDSPBufferSize(core, p_len, p_num) == FMOD_OK) {
            uint32_t bl = ReadVal(p_len);
            if (bl >= 64 && bl <= 16384) g_dsp_block_frames = bl;
        }
    }
    g_system_initialized = true;
    AudioStartPulling(g_guest_threads, g_dsp_block_frames);
    if (g_guest_threads) {
        ApiScope scope;
        wire::Driver_StartThread(g_dsp_block_frames);
    }
}

void DeactivateSystemAudio()
{
    g_system_initialized = false;
    /* Wake Guest/Host puller BEFORE joining so neither blocks */
    AudioStopPulling();
    if (g_guest_threads && g_running && !g_poisoned) {
        ApiScope scope;
        wire::Driver_StopThread();
    }
    AudioDrainToSink();
    AudioCloseSink();
}

/* ------------------------------------------------------------------ */
/* UserData, Bank Memory & Synthetic Parameter Tables                 */
/* ------------------------------------------------------------------ */

bool UserDataUpdateSlot(UserDataToken tok, void* host_userdata)
{
    return g_ud_table.update(tok, host_userdata);
}

UserDataToken UserDataAllocSlot(void* host_userdata)
{
    return g_ud_table.alloc(host_userdata);
}

void* UserDataLookupSlot(UserDataToken tok) { return g_ud_table.lookup(tok); }

void UserDataFreeSlot(UserDataToken tok) { g_ud_table.release(tok); }

void AuxUserDataSet(GuestHandle<FMOD_STUDIO_BUS> bus, void* host_userdata)
{
    if (!bus) return;
    ApiScope scope;
    for (auto& [b, ptr] : g_aux_ud) {
        if (b == bus) {
            ptr = host_userdata;
            return;
        }
    }
    if (!host_userdata) return;
    g_aux_ud.push_back({ bus, host_userdata }, 32u);
}

void* AuxUserDataGet(GuestHandle<FMOD_STUDIO_BUS> bus)
{
    if (!bus) return nullptr;
    ApiScope scope;
    for (const auto& [b, ptr] : g_aux_ud) {
        if (b == bus) return ptr;
    }
    return nullptr;
}

void TrackBankMemory(GuestHandle<FMOD_STUDIO_BANK> bank, GuestPtr<uint8_t> guest_buf)
{
    if (!bank || !guest_buf) return;
    ApiScope scope;
    g_bank_mem.push_back({ bank, guest_buf }, 16u);
}

bool HasBankMemory(GuestHandle<FMOD_STUDIO_BANK> bank)
{
    if (!bank) return false;
    ApiScope scope;
    for (const auto& [b, _] : g_bank_mem) {
        if (b == bank) return true;
    }
    return false;
}

bool HasAnyBankMemory()
{
    ApiScope scope;
    return !g_bank_mem.empty();
}

void ReleaseBankMemory(GuestHandle<FMOD_STUDIO_BANK> bank)
{
    if (!bank) return;
    ApiScope scope;
    for (uint32_t i = 0; i < g_bank_mem.size();) {
        if (g_bank_mem[i].bank == bank) {
            GuestHeapFree(g_bank_mem[i].buf);
            g_bank_mem.swap_erase(i);
        } else {
            i++;
        }
    }
}

void ReleaseAllBankMemory()
{
    ApiScope scope;
    for (const auto& [_, buf] : g_bank_mem) {
        GuestHeapFree(buf);
    }
    g_bank_mem.reset();
}

FMOD_STUDIO_PARAMETERINSTANCE* AllocSynthParam(
    GuestHandle<FMOD_STUDIO_EVENTINSTANCE> event_inst, const faux_wire_param_desc& pd
)
{
    ApiScope scope;

    /* Reuse existing synthetic handle for the same (event_inst, param_id) */
    for (uint32_t i = 0; i < kMaxSynthParams; i++) {
        SynthSlot& s = g_synth_params[i];
        if (s.used && s.entry.event_inst == event_inst &&
            s.entry.id.data1 == pd.id.data1 && s.entry.id.data2 == pd.id.data2) {
            return SynthParamToken { static_cast<uint16_t>(i), s.gen }.to_host();
        }
    }

    /* Prefer a free slot before evicting an active entry */
    uint32_t chosen = kMaxSynthParams;
    for (uint32_t step = 0; step < kMaxSynthParams; step++) {
        uint32_t idx = (g_synth_cursor + step) % kMaxSynthParams;
        if (!g_synth_params[idx].used) {
            chosen         = idx;
            g_synth_cursor = (idx + 1u) % kMaxSynthParams;
            break;
        }
    }
    if (chosen == kMaxSynthParams) {
        chosen = g_synth_cursor++ % kMaxSynthParams;
        Log(kLogWarn, "synth param table full (%u), evicting slot %u", kMaxSynthParams,
            chosen);
    }

    uint16_t slot = static_cast<uint16_t>(chosen);
    SynthSlot& s  = g_synth_params[slot];
    uint16_t gen  = static_cast<uint16_t>((s.gen + 1u) & SynthParamToken::kGenMask);
    if (gen == 0) gen = 1;

    s = {
        .entry = { .event_inst = event_inst, .id = pd.id, .index = pd.index },
        .gen   = gen,
        .used  = true,
    };

    return SynthParamToken { slot, gen }.to_host();
}

const SynthParamEntry* LookupSynthParam(const FMOD_STUDIO_PARAMETERINSTANCE* host_handle)
{
    SynthParamToken tok {};
    if (!SynthParamToken::from_host(host_handle, tok)) return nullptr;
    const SynthSlot& s = g_synth_params[tok.slot];
    return (s.used && s.gen == tok.gen) ? &s.entry : nullptr;
}

void ReclaimSynthParams(GuestHandle<FMOD_STUDIO_EVENTINSTANCE> event_inst)
{
    if (!event_inst) return;
    ApiScope scope;
    for (auto& s : g_synth_params) {
        if (s.used && s.entry.event_inst == event_inst) {
            uint16_t next_gen =
                static_cast<uint16_t>((s.gen + 1u) & SynthParamToken::kGenMask);
            if (next_gen == 0) next_gen = 1;
            s.entry = {};
            s.gen   = next_gen;
            s.used  = false;
        }
    }
}

#ifdef FAUXMOD_DIAG
namespace {

pthread_t g_diag_thread {};
std::atomic<bool> g_diag_running { false };
std::atomic<bool> g_diag_stop { false };
size_t g_diag_linear_mem_bytes = 0;
int g_diag_slices              = 50; // 5 s at 100 ms per slice

int ParseDiagIntervalSeconds()
{
    const char* env = getenv("FAUXMOD_DIAG_INTERVAL");
    if (!env || !env[0]) return 5;
    char* end = nullptr;
    long v    = strtol(env, &end, 10);
    if (!end || end == env || *end != '\0' || v <= 0) return 0;
    return v > 3600 ? 3600 : static_cast<int>(v);
}

void EmitDiagSnapshot(double wall_sec)
{
    const AudioDiagStats audio = GetAudioDiagStats();
    const WasiDiagStats wasi   = GetWasiDiagStats();
    const uint64_t calls       = g_guest_calls.load(std::memory_order_relaxed);
    Log(kLogInfo,
        "diag t=%.1fs: linear_mem=%.1fMB calls=%llu frames=%llu pcm_out=%.1fMB "
        "drop=%lluB underrun=%lluB ring=%u/%uB wasi_reads=%llu/%.1fMB "
        "host_reads=%llu fills=%llu seeks=%llu",
        wall_sec, static_cast<double>(g_diag_linear_mem_bytes) / 1048576.0,
        static_cast<unsigned long long>(calls),
        static_cast<unsigned long long>(audio.mixed_frames),
        static_cast<double>(audio.pcm_bytes_out) / 1048576.0,
        static_cast<unsigned long long>(audio.pcm_bytes_dropped),
        static_cast<unsigned long long>(audio.pcm_underrun_bytes), audio.ring_used,
        audio.ring_cap, static_cast<unsigned long long>(wasi.read_calls),
        static_cast<double>(wasi.read_bytes) / 1048576.0,
        static_cast<unsigned long long>(wasi.host_reads),
        static_cast<unsigned long long>(wasi.buffer_fills),
        static_cast<unsigned long long>(wasi.seeks));
}

void* DiagMonitorMain(void* unused)
{
    UNUSED(unused);
    const double t0 = NowMs();
    int elapsed     = 0;
    while (!g_diag_stop.load(std::memory_order_acquire)) {
        struct timespec ts = { 0, 100 * 1000 * 1000 };
        nanosleep(&ts, nullptr);
        if (g_diag_stop.load(std::memory_order_acquire)) break;
        if (++elapsed >= g_diag_slices) {
            elapsed = 0;
            EmitDiagSnapshot((NowMs() - t0) / 1000.0);
        }
    }
    EmitDiagSnapshot((NowMs() - t0) / 1000.0);
    return nullptr;
}

} // namespace

void DiagStartMonitor(size_t linear_mem_bytes)
{
    const int sec = ParseDiagIntervalSeconds();
    if (sec <= 0) return;
    if (g_diag_running.exchange(true, std::memory_order_acq_rel)) return;
    g_diag_linear_mem_bytes = linear_mem_bytes;
    g_diag_slices           = sec * 10;
    g_diag_stop.store(false, std::memory_order_release);
    if (pthread_create(&g_diag_thread, nullptr, DiagMonitorMain, nullptr) != 0) {
        g_diag_running.store(false, std::memory_order_release);
    }
}

void DiagStopMonitor()
{
    if (!g_diag_running.exchange(false, std::memory_order_acq_rel)) return;
    g_diag_stop.store(true, std::memory_order_release);
    pthread_join(g_diag_thread, nullptr);
    g_diag_linear_mem_bytes = 0;
}
#endif

} // namespace faux

/* ------------------------------------------------------------------ */
/* Public C control surface (include/fauxmod/fauxmod.h)               */
/* ------------------------------------------------------------------ */

extern "C" {

FAUX_PUBLIC int fauxmod_start(const fauxmod_config* config)
{
    using namespace faux;
    if (!config) return -1;
    if (g_running) return 0;

    AcquireApiLock();
    g_cfg                 = *config;
    const char* mod_label = config->module_name ? config->module_name : "(unnamed)";
    g_error_count         = 0;
    g_last_error[0]       = '\0';
    g_poisoned            = false;
    g_runtime_owned       = false;
    g_system_initialized  = false;
    g_dsp_lock_depth      = 0;
    g_core_system         = GuestHandle<FMOD_SYSTEM> {};
    g_studio_system       = GuestHandle<FMOD_STUDIO_SYSTEM> {};
    g_guest_sdk_version   = 0;
    g_guest_threads       = false;
#ifdef FAUXMOD_DIAG
    g_guest_calls.store(0, std::memory_order_relaxed);
#else
    g_guest_calls         = 0;
#endif
    memset(g_wire_fns, 0, sizeof(g_wire_fns));

    bool runtime_inited = false;
    auto abort_start    = [&]() -> int {
        if (g_env) {
            wasm_runtime_destroy_exec_env(g_env);
            g_env = nullptr;
        }
        if (g_inst) {
            wasm_runtime_deinstantiate(g_inst);
            g_inst = nullptr;
        }
        if (g_module) {
            wasm_runtime_unload(g_module);
            g_module = nullptr;
        }
        free(g_module_bytes_owned);
        g_module_bytes_owned = nullptr;
        g_running            = false;
        g_poisoned           = false;
        g_guest_sdk_version  = 0;
        g_guest_threads      = false;
        g_scratch_base       = {};
        g_scratch_cursor     = 0;
        memset(g_wire_fns, 0, sizeof(g_wire_fns));
        WasiReset();
        bool destroy_owned = runtime_inited && g_runtime_owned;
        void (*destroy_cb)(void) =
            (runtime_inited && !g_runtime_owned) ? g_cfg.runtime_destroy : nullptr;
        g_runtime_owned   = false;
        g_cfg.module_path = nullptr;
        g_cfg.module_name = nullptr;
        ReleaseApiLock();
        if (destroy_owned) {
            wasm_runtime_destroy();
        } else if (destroy_cb) {
            destroy_cb();
        }
        return -1;
    };

    g_fs_root[0]  = '\0';
    g_fs_root_len = 0;
    if (config->fs_root) {
        strncpy(g_fs_root, config->fs_root, sizeof(g_fs_root) - 1);
        g_fs_root[sizeof(g_fs_root) - 1] = '\0';
        g_fs_root_len                    = static_cast<uint32_t>(strlen(g_fs_root));
    }
    g_fs_writable = (config->fs_writable != 0);

    uint32_t stack = config->stack_size ? config->stack_size : 256u * 1024u;
    uint32_t ring  = config->ring_bytes ? config->ring_bytes : 64u * 1024u;
    AudioResetRing(ring, config->sink, config->sink_high_water_bytes);

    if (config->runtime_init) {
        if (config->runtime_init() != 0) {
            SetLastError("platform runtime_init failed");
            return abort_start();
        }
        runtime_inited = true;
    } else {
        if (!wasm_runtime_init()) {
            SetLastError("wasm_runtime_init failed");
            return abort_start();
        }
        runtime_inited  = true;
        g_runtime_owned = true;
    }

#if WASM_ENABLE_THREAD_MGR != 0
    wasm_runtime_set_max_thread_num(16);
#endif

    if (!wasm_runtime_register_natives(
            "fauxmod", g_fauxmod_imports,
            static_cast<uint32_t>(std::size(g_fauxmod_imports))
        )) {
        SetLastError("cannot register 'fauxmod' imports");
        return abort_start();
    }
    WasiRegister();

    if (LoadModuleImage(config) != 0) {
        return abort_start();
    }

    char err[512] {};
    g_inst = wasm_runtime_instantiate(g_module, stack, 0, err, sizeof(err));
    if (!g_inst) {
        SetLastError("instantiate failed: %s", err);
        Log(kLogError, "instantiate failed: %s", err);
        return abort_start();
    }

    uint32_t exec_stack = config->exec_stack_size ? config->exec_stack_size : 64u * 1024u;
    g_env               = wasm_runtime_create_exec_env(g_inst, exec_stack);
    if (!g_env) {
        SetLastError("cannot create exec env");
        return abort_start();
    }
    g_running = true;

    if (!CallGuestInit() || !ResolveWireExports()) {
        return abort_start();
    }

    g_scratch_base   = GuestHeapAlloc(kScratchTotalBytes);
    g_scratch_cursor = 0;

    /* Handshake canonical wire protocol & inspect Guest capabilities */
    bool abi_ok = false;
    faux_wire_abi_info info {};
    {
        ApiScope scope;
        auto p_info = scope.alloc<faux_wire_abi_info>();
        if (p_info && wire::GetABIInfo(p_info) == FMOD_OK) {
            info   = ReadVal(p_info);
            abi_ok = true;
        }
    }
    if (!abi_ok) {
        SetLastError("guest module missing faux_wire_GetABIInfo");
        return abort_start();
    }
    if (info.magic != FAUX_WIRE_MAGIC ||
        info.wire_version != FAUX_WIRE_PROTOCOL_VERSION) {
        SetLastError(
            "wire ABI mismatch (magic=0x%x ver=%u)", info.magic, info.wire_version
        );
        return abort_start();
    }
    g_guest_sdk_version = info.sdk_version;
    g_guest_threads =
        (info.has_threads != 0) &&
        (wasm_runtime_lookup_function(g_inst, "wasi_thread_start") != nullptr);

    const char* dbg = getenv("FAUXMOD_DEBUG");
    if (dbg && dbg[0] == '1') {
        ApiScope scope;
        wire::Debug_Initialize(
            static_cast<uint32_t>(FMOD_DEBUG_LEVEL_LOG),
            static_cast<int32_t>(FMOD_DEBUG_MODE_TTY),
            GuestPtr<const char>(0)
        );
    }

    if (!g_atexit_registered) {
        atexit(AtExitFinalize);
        g_atexit_registered = true;
    }

    Log(kLogInfo,
        "module '%s' started (guest SDK 0x%08x, threads=%s, linear_mem=%zu MiB)",
        mod_label, g_guest_sdk_version, g_guest_threads ? "yes" : "no",
        fauxmod_guest_memory_bytes() / (1024u * 1024u));

    /* Do not retain caller stack pointers after startup */
    g_cfg.module_path = nullptr;
    g_cfg.module_name = nullptr;

#ifdef FAUXMOD_DIAG
    size_t linear_mem_bytes = fauxmod_guest_memory_bytes();
#endif
    ReleaseApiLock();
#ifdef FAUXMOD_DIAG
    DiagStartMonitor(linear_mem_bytes);
#endif
    return 0;
}

FAUX_PUBLIC void fauxmod_stop(void)
{
    using namespace faux;
#ifdef FAUXMOD_DIAG
    DiagStopMonitor();
#endif
    /* Stop Host/Guest pullers BEFORE acquiring g_api_lock to prevent deadlock */
    AudioStopPulling();

    AcquireApiLock();
    if (!g_running) {
        ReleaseApiLock();
        return;
    }

    bool leave_instance = false;
    if (g_guest_threads && g_inst && !g_poisoned) {
        wire::Driver_StopThread();
        if (g_studio_system || g_core_system) {
            int32_t r      = -1;
            int rc         = 0;
            const char* fn = nullptr;
            if (g_studio_system) {
                fn = wire::OpName(wire::Studio_System_Release.op);
                rc = wire::Studio_System_Release.raw(&r, g_studio_system);
            } else {
                fn = wire::OpName(wire::System_Release.op);
                rc = wire::System_Release.raw(&r, g_core_system);
            }
            leave_instance = (rc != 0 || r != FMOD_OK);
            Log(kLogInfo, "stop: %s on game's behalf -> rc=%d result=%d%s", fn, rc,
                static_cast<int>(r),
                leave_instance ? " (leaving instance to kernel)" : "");
        }
    }

    AudioDrainToSink();
    AudioCloseSink();
    AudioClearOutputPlugins();

    if (!leave_instance) {
        ReleaseAllBankMemory();
    } else {
        g_bank_mem.reset();
    }

    ResetInternedStrings();
    g_ud_table.reset();
    g_aux_ud.reset();
    ResetSynthParams();

    if (leave_instance) {
        g_env                = nullptr;
        g_inst               = nullptr;
        g_module             = nullptr;
        g_module_bytes_owned = nullptr;
    } else {
        if (g_env) wasm_runtime_destroy_exec_env(g_env);
        if (g_inst) wasm_runtime_deinstantiate(g_inst);
        if (g_module) wasm_runtime_unload(g_module);
        free(g_module_bytes_owned);
        g_module_bytes_owned = nullptr;
        g_env                = nullptr;
        g_inst               = nullptr;
        g_module             = nullptr;
    }

    g_running            = false;
    g_poisoned           = false;
    g_system_initialized = false;
    g_core_system        = GuestHandle<FMOD_SYSTEM> {};
    g_studio_system      = GuestHandle<FMOD_STUDIO_SYSTEM> {};
    g_scratch_base       = {};
    g_scratch_cursor     = 0;
    memset(g_wire_fns, 0, sizeof(g_wire_fns));
    g_auto_tried = false;

    if (!leave_instance) {
        WasiReset();
    }
    Log(kLogInfo, "shim stopped (pcm out %llu bytes, dropped %llu)",
        static_cast<unsigned long long>(AudioPcmBytesOut()),
        static_cast<unsigned long long>(AudioPcmBytesDropped()));

    bool destroy_owned = g_runtime_owned && !leave_instance;
    void (*destroy_cb)(void) =
        (!g_runtime_owned && !leave_instance) ? g_cfg.runtime_destroy : nullptr;
    g_runtime_owned   = false;
    g_cfg.module_path = nullptr;
    g_cfg.module_name = nullptr;

    ReleaseDspLockHold();
    ReleaseApiLock();

    if (destroy_owned) {
        wasm_runtime_destroy();
    } else if (destroy_cb) {
        destroy_cb();
    }
}

FAUX_PUBLIC int fauxmod_is_started(void) { return faux::g_running ? 1 : 0; }

FAUX_PUBLIC const char* fauxmod_last_error(void) { return faux::GetLastError(); }

FAUX_PUBLIC size_t fauxmod_guest_memory_bytes(void)
{
    using namespace faux;
    if (!g_running || !g_inst) return 0;
    wasm_memory_inst_t mem = wasm_runtime_get_default_memory(g_inst);
    if (!mem) return 0;
    return static_cast<size_t>(wasm_memory_get_cur_page_count(mem)) *
           static_cast<size_t>(wasm_memory_get_bytes_per_page(mem));
}

FAUX_PUBLIC int fauxmod_module_imports(
    const void* bytes, uint32_t len,
    void (*report)(
        void* user, const char* module, const char* field, int kind, const char* typesig
    ),
    void* user
)
{
    if (!bytes || len == 0) return -1;
    char err[256] {};
    wasm_module_t mod = wasm_runtime_load(
        const_cast<uint8_t*>(static_cast<const uint8_t*>(bytes)), len, err, sizeof(err)
    );
    if (!mod) {
        faux::SetLastError("module load failed: %s", err);
        return -1;
    }
    uint32_t n = wasm_runtime_get_import_count(mod);
    for (uint32_t i = 0; i < n; i++) {
        wasm_import_t imp {};
        char sig[64] {};
        wasm_runtime_get_import_type(mod, static_cast<int32_t>(i), &imp);
        if (imp.kind == WASM_IMPORT_EXPORT_KIND_FUNC && imp.u.func_type) {
            uint32_t np = wasm_func_type_get_param_count(imp.u.func_type);
            uint32_t nr = wasm_func_type_get_result_count(imp.u.func_type);
            size_t k    = 0;
            sig[k++]    = '(';
            for (uint32_t p = 0; p < np && k + 3 < sizeof(sig); p++) {
                switch (wasm_func_type_get_param_valkind(imp.u.func_type, p)) {
                case WASM_I32: sig[k++] = 'i'; break;
                case WASM_I64: sig[k++] = 'I'; break;
                case WASM_F32: sig[k++] = 'f'; break;
                case WASM_F64: sig[k++] = 'F'; break;
                default:       sig[k++] = '?'; break;
                }
            }
            sig[k++] = ')';
            for (uint32_t p = 0; p < nr && k + 2 < sizeof(sig); p++) {
                switch (wasm_func_type_get_result_valkind(imp.u.func_type, p)) {
                case WASM_I32: sig[k++] = 'i'; break;
                case WASM_I64: sig[k++] = 'I'; break;
                case WASM_F32: sig[k++] = 'f'; break;
                case WASM_F64: sig[k++] = 'F'; break;
                default:       sig[k++] = '?'; break;
                }
            }
            sig[k] = '\0';
        }
        if (report)
            report(user, imp.module_name, imp.name, static_cast<int>(imp.kind), sig);
    }
    wasm_runtime_unload(mod);
    return static_cast<int>(n);
}

} // extern "C"
