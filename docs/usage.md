# Usage

## Linux shared library

Put `build/` on `LD_LIBRARY_PATH` and put `fmod.aot` (or `fmod.wasm`) in the
working directory, next to the executable, or next to `libfauxmod.so`:

```sh
LD_LIBRARY_PATH="$PWD/build" ./your-app
```

## Module discovery

If `FAUXMOD_MODULE` is not set, `fauxmod` starts lazily on the first FMOD
system creation call and looks for `fmod.{aot,wasm}`, `fauxmod.{aot,wasm}`, or
a flavor name (`fmod{204t,204,203t,203,202s,202,110s,110}.{aot,wasm}`, trying
`110*` first on a 1.10 host build and `204t`/`203t` first on 2.x):

- Linux: `.`, the directory containing `libfauxmod.so`, and `/proc/self/exe`'s
  directory.
- Nintendo Switch: `.` and `romfs:/`.

Setting `FAUXMOD_MODULE` bypasses discovery and loads only that path.

## Environment variables

| Variable | Notes |
|---|---|
| `FAUXMOD_MODULE` | Path to guest `.aot` or `.wasm` image |
| `FAUXMOD_FS_ROOT` | Read-only root prepended to guest file paths |
| `FAUXMOD_DSP_BUFFER` | Mixer block size in frames (`64`-`8192`; default `512` ST, `1024` MT) |
| `FAUXMOD_NO_SDL` | Set to `1` to disable auto-registering `FMOD_SDL` |
| `FAUXMOD_PCM_CAPTURE` | Dump mixed PCM output to a WAV file |
| `FAUXMOD_DEBUG` | Set to `1` for debug logs |

## C embedder API

See [../include/fauxmod/fauxmod.h](../include/fauxmod/fauxmod.h) for explicit
startup and static symbol lookup:

- `fauxmod_start(const fauxmod_config *)` / `fauxmod_stop(void)`: start from a
  file path or memory buffer, install a custom `fauxmod_sink`, and stop cleanly.
- `fauxmod_lookup(dso, name)`: look up `"fmod"`, `"fmodstudio"`, or `"fmod_SDL"`
  entry points (also wrapped by `getsym_fauxmod`, `getsym_fauxmodStudio`, and
  `getsym_fauxmodSdl`).
