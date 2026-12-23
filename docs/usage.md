# Usage

## Module discovery

On Linux, point `LD_LIBRARY_PATH` at the build directory and place a `.faux.aot`
or `.faux.wasm` module in the working directory, next to the executable, or
next to `libfauxmod.so`:

```sh
LD_LIBRARY_PATH="$PWD/build" ./your-app
```

On Nintendo Switch, put an `aarch64` `.faux.aot` module in the working
directory or `romfs:/`.

When `FAUXMOD_MODULE` is unset, `fauxmod` initializes lazily on the first FMOD
system creation call and searches for `fmod.faux.{aot,wasm}` or a flavor-named
`fmod<flavor>.faux.{aot,wasm}`, preferring `.faux.aot` and matching the host's
1.10 or 2.x generation first.
See `DiscoverDefaultModule` in `src/core/runtime.cpp` for the exact probe order.

Setting `FAUXMOD_MODULE` bypasses discovery and loads only that path.

## Environment variables

| Variable | Notes |
|---|---|
| `FAUXMOD_MODULE` | Explicit path to guest `.faux.aot` or `.faux.wasm` module |
| `FAUXMOD_FS_ROOT` | Read-only prefix prepended to guest file paths |
| `FAUXMOD_DSP_BUFFER` | Mixer block size in frames |
| `FAUXMOD_NO_SDL` | Set to `1` to skip auto-registering `FMOD_SDL` |
| `FAUXMOD_PCM_CAPTURE` | Write mixed PCM output to a WAV path |
| `FAUXMOD_DEBUG` | Set to `1` for verbose runtime logs |

## C embedder API

`include/fauxmod/fauxmod.h` exposes explicit lifecycle control and static symbol
resolution for hosts without `dlopen`:

- `fauxmod_start` and `fauxmod_stop` boot a module from a file path or memory
  buffer, attach an optional `fauxmod_sink`, and shut down the mixer thread
  cleanly before exit.
- `fauxmod_lookup` and the per-library wrappers `getsym_fauxmod`,
  `getsym_fauxmodStudio`, and `getsym_fauxmodSdl` resolve `"fmod"`,
  `"fmodstudio"`, and `"fmod_SDL"` symbols.
