# Architecture

`fauxmod` has three major components:

- `src/abi/`: host C (`FMOD_*`, `FMOD5_*`) and C++ (`FMOD::*`, `FMOD::Studio::*`)
  wrappers compiled against headers extracted from `-DFAUXMOD_FMOD_SDK`.
- `src/core/`: WAMR lifecycle, wasip1 file I/O, linear-memory marshalling,
  demand-driven audio puller, and `fauxmod_SDL.c`.
- `guest/`: `wasm32-wasip1` and `wasm32-wasip1-threads` shims linked with an
  FMOD HTML5 SDK archive, and optional `guest/override/` function overrides.

## Wire boundary

`include/fauxmod_wire_ops.def` defines the cross-boundary wire operations using
fixed-width structs from `include/fauxmod_wire.h`:

- `src/core/wire_host.hpp` expands the table into typed `faux::wire::*` host
  callers taking `GuestHandle<Tag>` and `GuestPtr<T>`.
- `guest/fauxmod_guest_wire.cpp` expands the same table into `faux_wire_*`
  exports checked against the vendor FMOD headers.

Normalizing enums, struct layouts, and parameter IDs at this boundary lets
either a 1.10 or 2.x host build run any supported 1.10, 2.02, 2.03, or 2.04
guest module.

## Memory, handles, and C++ ABI

Guest modules link with fixed linear memory (`--initial-memory` equal to `--max-memory`),
so `wasi-threads` workers never race a relocating `memory.grow`.

On Nintendo Switch, WAMR maps AOT code through `core/shared/platform/horiz` and
`<switch/kernel/jit.h>`.

Per-call strings and out-parameters allocate from a small `ApiScope` bump
scratch region in `src/core/boundary.hpp`, falling back to guest `malloc` for
larger buffers.

Guest object offsets are passed to the host as opaque handles, with the
high bit reserved for synthetic 1.10 parameter handles.
64-bit host `userdata` pointers stay in a generation-counted table in `src/core/runtime.cpp`.

`src/abi/cpp_forward.hpp` derives C++ method signatures from `<fmod.hpp>` and
`<fmod_studio.hpp>` and forwards each call to its C entry point. The library
links through the C compiler driver without depending on C++ stdlib.

## Audio and threading

`guest/fauxmod_guest_driver.cpp` installs POSIX/WASI file callbacks and a
`MIX_DIRECT` output plugin on the guest `FMOD_SYSTEM` before initialization:

- Threaded 2.03 and 2.04 guests run FMOD's own Studio update and async I/O
  threads inside WAMR. A guest mixer `pthread` blocks on `fauxmod_audio_wait`,
  pulls from `readfrommixer`, and returns PCM via `fauxmod_audio_submit`.
- Single-threaded guests run synchronous updates and stream decoding, pulled on
  demand by `src/core/audio_puller.cpp` through `Driver_Mix`.

Mixed PCM passes through a host ring buffer into either a custom `fauxmod_sink`
or a registered `FMOD_OUTPUT_DESCRIPTION` plugin, defaulting to SDL3.
