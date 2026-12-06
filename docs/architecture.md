# Architecture

`fauxmod` splits into three layers:

- `src/abi/` compiles against the FMOD headers extracted from `-DFAUXMOD_FMOD_SDK`
  and exports the host C (`FMOD_*`, `FMOD5_*`) and C++ (`FMOD::*`,
  `FMOD::Studio::*`) entry points.
- `src/core/` hosts the WAMR runtime, WASI preview1 file I/O, linear-memory
  marshalling, audio puller, and built-in SDL plugin.
- `guest/` compiles against an FMOD HTML5 SDK archive and links into a
  standalone `wasm32` module exporting the wire entry points.

## Wire boundary

`include/fauxmod_wire_ops.def` lists the wire operations once, using FMOD's
`Class_Method` names and fixed-width POD structs from `include/fauxmod_wire.h`.
The same table expands on both sides:

- On the host (`src/core/wire_host.hpp`), it generates typed `faux::wire::*`
  wrappers taking `GuestHandle<Tag>` and `GuestPtr<T>`.
- In the guest (`guest/fauxmod_guest_wire.cpp`), it declares the `extern "C"`
  `faux_wire_*` exports and checks each binding against the vendor FMOD headers.

Because enums, struct layouts, and parameter addressing are normalized at this
boundary, a 1.10 host build and a 2.x host build can both load any supported
guest module (1.10, 2.02, 2.03, or 2.04).

## Memory and handles

Guest modules link with fixed linear memory (`--initial-memory == --max-memory`,
128 MiB by default) so memory never grows or relocates while `wasi-threads`
workers are running.

Strings and out-parameters for each call are staged in a small bump scratch
region inside guest memory (`ApiScope` in `src/core/boundary.hpp`), falling
back to guest `malloc` for larger buffers.

Guest FMOD object pointers live below 2 GiB (`< 0x80000000`) and are returned
to host callers as opaque pointers; bit 31 is reserved for host-synthesized
1.10 parameter handles. Host `void *` userdata pointers cannot fit in 32-bit
guest pointers, so they are kept in a host slot table (`src/core/runtime.cpp`)
and referenced by `(generation << 16) | index` tokens stored on the guest
objects.

## C++ ABI

`src/abi/cpp_forward.hpp` derives `FMOD::*` and `FMOD::Studio::*` method
signatures directly from the vendor `<fmod.hpp>` and `<fmod_studio.hpp>`
headers (`MemFnTrait`) and forwards each method to its C counterpart. Host code
is built with `-fno-exceptions -fno-rtti -fno-threadsafe-statics` and linked
with the C driver so the resulting library does not depend on `libstdc++` or
`libc++`.

## Audio and threads

`guest/fauxmod_guest_driver.cpp` registers a `MIX_DIRECT` output plugin and
POSIX/WASI file callbacks on the guest `FMOD_SYSTEM` before `init`:

- Threaded guests (`203t`, `204t`, `wasm32-wasip1-threads`) let FMOD run its own
  Studio update and async I/O threads inside WAMR. A guest mixer `pthread`
  blocks on `fauxmod_audio_wait`, calls `readfrommixer`, and hands blocks back
  through `fauxmod_audio_submit`.
- Single-threaded guests (`110s`, `202s`) run with
  `FMOD_STUDIO_INIT_SYNCHRONOUS_UPDATE | FMOD_STUDIO_INIT_LOAD_FROM_UPDATE` and
  `FMOD_INIT_STREAM_FROM_UPDATE`. A host thread (`src/core/audio_puller.cpp`)
  calls `Driver_Mix` on demand when the output sink needs audio.

Mixed PCM goes through a host ring buffer into either a custom `fauxmod_sink`
or a registered `FMOD_OUTPUT_DESCRIPTION` plugin (by default the SDL3 plugin in
`src/core/fauxmod_SDL.c`).
