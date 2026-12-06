/* fauxmod.h - native64 <-> wasm32 ABI shim for FMOD HTML5 modules.
 *
 * Architecture
 * ------------
 * FMOD HTML5 libraries (1.10, 2.02, 2.03, and 2.04) are linked with wasi-sdk
 * and guest wire/driver adapters into standalone wasm32 modules (guest/Makefile).
 * At runtime, fauxmod loads the module into an embedded WAMR instance and
 * exposes the FMOD Core & Studio C and C++ ABI ("fmod", "fmodstudio",
 * "fmod_SDL").
 *
 * Cross-boundary invariants:
 *   - Guest linear memory uses a fixed reservation (--initial-memory ==
 *     --max-memory).
 *   - FMOD object handles travel as validated 32-bit guest offsets (0 == NULL;
 *     bit 31 is reserved for host-synthesized parameter handles).
 *   - C strings and out-parameters are marshalled through a bump scratch region
 *     in guest memory.
 *   - Cross-boundary structs use fixed-width scalar fields verified by
 *     compile-time size assertions (include/fauxmod_wire.h).
 *   - Host userdata pointers are mapped via generation-counted tokens stored on
 *     the corresponding guest objects.
 *
 * Runtime host services consist of a thread-safe WASI preview1 subset
 * (src/core/wasi_preview1.cpp), demand-driven audio pulling from the guest
 * MIX_DIRECT output plugin (guest/fauxmod_guest_driver.cpp), and the "fauxmod"
 * native import module.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FAUXMOD_H
#define FAUXMOD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FAUXMOD_API_VERSION 1
#define FAUXMOD_BRIDGE_API_VERSION FAUXMOD_API_VERSION

/* ------------------------------------------------------------------------
 * PCM sink.
 *
 * The guest output driver (guest/fauxmod_guest_driver.cpp) negotiates 48 kHz
 * stereo PCM16 by default unless adjusted by open(); negotiated values are
 * configured on the guest mixer before initialization.
 * ------------------------------------------------------------------------ */
enum {
    FAUXMOD_SAMPLE_PCM16 = 0,
    FAUXMOD_SAMPLE_PCM24 = 1,
    FAUXMOD_SAMPLE_PCM32 = 2,
    FAUXMOD_SAMPLE_FLOAT = 3
};

typedef struct fauxmod_sink {
    const char *name;
    /* Returns 0 on success. May adjust the rate, channel count and format
     * that the guest offered. */
    int (*open)(void *user, int *rate, int *channels, int *format,
                int dspbufferlength, int dspnumbuffers);
    void (*close)(void *user);
    /* data is interleaved in the negotiated format; returns bytes accepted
     * (may be less than bytes when the device is ahead). */
    uint32_t (*push)(void *user, const void *data, uint32_t bytes);
    int (*queued_bytes)(void *user);
    void *user;
} fauxmod_sink;

typedef struct fauxmod_config {
    /* Module image: wasm or AOT bytes. Required unless module_path is set. */
    const void *module_bytes;
    uint32_t module_bytes_len;
    const char *module_path;      /* alternative to module_bytes            */
    const char *module_name;      /* diagnostics only                       */

    uint32_t stack_size;          /* guest stack, default 256 KiB           */
    uint32_t exec_stack_size;     /* native->guest call stack, default 64KiB*/
    uint32_t ring_bytes;          /* PCM ring, default 64 KiB               */
    int sink_high_water_bytes;    /* default: four PCM DSP buffers          */

    /* Optional override of the WASI read-only root; guest absolute paths are
     * used as-is when empty. */
    const char *fs_root;
    int fs_writable;              /* default 0: path_open rejects writes    */

    fauxmod_sink *sink;           /* NULL: built-in FMOD_SDL output plugin  */

    void (*log)(void *user, int level, const char *msg);
    void *log_user;
    int log_level;                /* 0..3, default 2                        */

    /* Optional platform hook: initialise the WAMR runtime.  NULL uses
     * wasm_runtime_init() (host / linuxnx).  Horizon passes the libnx/libounce
     * platform initialiser here. */
    int (*runtime_init)(void);
    void (*runtime_destroy)(void);
} fauxmod_config;

/* Starts the embedded runtime, loads the module and calls _initialize.
 * Returns 0 on success, negative on failure (details via the log callback). */
int fauxmod_start(const fauxmod_config *config);
void fauxmod_stop(void);
int fauxmod_is_started(void);
const char *fauxmod_last_error(void);

/* Bytes currently reserved for the guest's linear memory (0 when stopped). */
size_t fauxmod_guest_memory_bytes(void);

/* Dumps the import list of a module image (used by the build/verification
 * tooling and by the shim's own contract check). Returns 0 on success. */
int fauxmod_module_imports(const void *bytes, uint32_t len,
                           void (*report)(void *user, const char *module,
                                          const char *field, int kind,
                                          const char *typesig),
                           void *user);

/* ------------------------------------------------------------------------
 * Symbol surface for the CoreCLR native resolver.
 * `dso` is "fmod", "fmodstudio" or "fmod_SDL".
 * ------------------------------------------------------------------------ */
void *fauxmod_lookup(const char *dso, const char *name);

/* Exported in addition to the FMOD_* surface so the resolver can serve the
 * dl-shim (native/shared/dl_shim_fmod) symbol providers:
 *   getsym_fauxmod(name)       - "fmod" surface
 *   getsym_fauxmodStudio(name) - "fmodstudio" surface
 *   getsym_fauxmodSdl(name)    - "fmod_SDL" surface
 */
void *getsym_fauxmod(const char *name);
void *getsym_fauxmodStudio(const char *name);
void *getsym_fauxmodSdl(const char *name);

#ifdef __cplusplus
}
#endif
#endif /* FAUXMOD_H */
