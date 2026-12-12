/* SPDX-License-Identifier: Zlib */
#ifndef WASI_SPAWN_H
#define WASI_SPAWN_H

#include <stdint.h>

#define WASI_SPAWN_STDOUT_APPEND  (1u << 0)
#define WASI_SPAWN_STDERR_APPEND  (1u << 1)
#define WASI_SPAWN_STDERR_TO_OUT  (1u << 2)

/*
 * Synchronous child process execution imported from the WASI host.
 * Returns child exit code (0..255), or negative errno (-ENOENT, etc.) on launch error.
 */
__attribute__((import_module("env"), import_name("wasi_spawn")))
extern int32_t __wasi_spawn(
    const char *program,
    const char *const *argv,
    const char *const *envp,
    const char *cwd,
    const char *stdin_path,
    const char *stdout_path,
    const char *stderr_path,
    uint32_t flags
);

#endif /* WASI_SPAWN_H */
