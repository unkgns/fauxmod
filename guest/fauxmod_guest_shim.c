/* fauxmod_guest_shim.c - wasm32 runtime shims for relinked FMOD HTML5 modules.
 *
 * Supplies the minimal Emscripten / JS / atomic / sleep entry points referenced
 * by vendor FMOD HTML5 archives across 1.10, 2.02, 2.03, and 2.04.
 *
 * SPDX-License-Identifier: Zlib
 */
#include <stddef.h>
#include <stdint.h>

#include "../include/fauxmod_wire.h"

#define FAUXMOD_IMPORT(name, decl) \
    __attribute__((import_module("fauxmod"), import_name(name))) decl

// clang-format off
FAUXMOD_IMPORT("fauxmod_log",         void   fauxmod_log(const char* msg, int len));
FAUXMOD_IMPORT("fauxmod_now_ms",      double fauxmod_now_ms(void));
FAUXMOD_IMPORT("fauxmod_unsupported", void   fauxmod_unsupported(int tag));
FAUXMOD_IMPORT("fauxmod_sleep_ms",    void   fauxmod_sleep_ms(int ms));
// clang-format on

double emscripten_get_now(void) { return fauxmod_now_ms(); }

static bool substr_in_guest_cstr(unsigned base, const char* needle)
{
    unsigned limit = (unsigned)__builtin_wasm_memory_size(0) * 65536u;
    if (base == 0 || base >= limit) return false;
    if (limit - base > 4096u) limit = base + 4096u;

    for (unsigned i = base; i < limit; i++) {
        unsigned k = 0;
        while (needle[k] && i + k < limit &&
               *(const char*)(uintptr_t)(i + k) == needle[k]) {
            k++;
        }
        if (!needle[k]) return true;
        if (*(const char*)(uintptr_t)i == '\0') break;
    }
    return false;
}

static bool emscripten_is_benign_env_probe(int code)
{
    unsigned base = (unsigned)code;
    return substr_in_guest_cstr(base, "Module.window") ||
           substr_in_guest_cstr(base, "Module.mInputRegistered");
}

static void emscripten_log_impl(int, const char* msg)
{
    if (!msg) return;

    int n = 0;
    while (msg[n] && n < 1023) n++;
    fauxmod_log(msg, n);
}

#if defined(FAUXMOD_GUEST_SDK202) || defined(FAUXMOD_GUEST_SDK203) || \
    defined(FAUXMOD_GUEST_SDK204)
void emscripten_log(int flags, const char* msg, int) { emscripten_log_impl(flags, msg); }
#elif defined(FAUXMOD_GUEST_SDK110)
void emscripten_log(int flags, const char* msg) { emscripten_log_impl(flags, msg); }
#else
#error \
    "Define FAUXMOD_GUEST_SDK110, FAUXMOD_GUEST_SDK202, FAUXMOD_GUEST_SDK203, or FAUXMOD_GUEST_SDK204"
#endif

#if defined(FAUXMOD_GUEST_SDK203) || defined(FAUXMOD_GUEST_SDK204)
int emscripten_asm_const_int(int code, int, int)
{
    if (emscripten_is_benign_env_probe(code)) return 0;
    fauxmod_unsupported(FAUX_WIRE_TAG_ASM_CONST);
    return 0;
}
#else
int emscripten_asm_const_int(int code, ...)
{
    if (emscripten_is_benign_env_probe(code)) return 0;
    fauxmod_unsupported(FAUX_WIRE_TAG_ASM_CONST);
    return 0;
}
#endif

/* FMOD 2.04 JS semaphore stubs referenced alongside POSIX sem_wait / sem_post. */
void bsem_create_js(int, int) {}
void bsem_destroy_js(int) {}
void bsem_signal_js(int) {}
int bsem_wait_js(int) { return -1; }
int __asyncjs__bsem_wait_js(int) { return -1; }

#if defined(FAUXMOD_GUEST_THREADS)
#include <pthread.h>

int gettid(void) { return (int)(uintptr_t)pthread_self(); }
#else
unsigned long long __atomic_load_8(const volatile void* p, int)
{
    return *(const volatile unsigned long long*)p;
}

void __atomic_store_8(volatile void* p, unsigned long long v, int)
{
    *(volatile unsigned long long*)p = v;
}

unsigned long long __atomic_fetch_add_8(volatile void* p, unsigned long long v, int)
{
    unsigned long long o             = *(volatile unsigned long long*)p;
    *(volatile unsigned long long*)p = o + v;
    return o;
}
#endif

int usleep(unsigned usecs)
{
    int ms = (int)(usecs / 1000u);
    if (ms <= 0) ms = 1;
    fauxmod_sleep_ms(ms);
    return 0;
}
