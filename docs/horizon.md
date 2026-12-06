# Nintendo Switch (Horizon)

On Switch, `fauxmod` builds static archives (`libfauxmod.a` and
`libwamr_horiz.a`) using WAMR's `core/shared/platform/horiz` backend, which
uses `<switch/kernel/jit.h>` for AOT code mappings.

## Cross-compiling

Set `DEVKITPRO` and pass either the `libnx` or `libounce` toolchain file:

```sh
# Switch 1 (libnx)
DEVKITPRO=/opt/devkitpro cmake -S . -B build-horiz-nx -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake \
  -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi20315html5.zip \
  -DFAUXMOD_SDL=OFF
cmake --build build-horiz-nx

# Switch 2 (libounce)
DEVKITPRO=/opt/devkitpro cmake -S . -B build-horiz-ounce -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/libounce/cmake/Switch2.cmake \
  -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi20315html5.zip \
  -DFAUXMOD_SDL=OFF
cmake --build build-horiz-ounce
```

If building with `-DFAUXMOD_SDL=ON` (the default), either install SDL3 into
devkitPro portlibs or pass `-DFAUXMOD_SDL3_INCLUDE_DIRS="<dir1>;<dir2>"`. Use
`-DFAUXMOD_SDL3_PREFIX_HEADER=/path/to/prefix.h` if your SDL3 build renames
symbols via a prefix header.

## Linking and runtime setup

Link both `libfauxmod.a` and `libwamr_horiz.a` into the `.nro`, and ship an
`aarch64` AOT guest module (built with `make -C guest ... AOT=1`).

Place the module as `fmod.aot` (or its flavor name, e.g. `fmod203t.aot`) in the
working directory or `romfs:/`, or pass an explicit path via `FAUXMOD_MODULE`
or `fauxmod_config::module_path`.

Static hosts without `dlopen` can resolve FMOD symbols through
`fauxmod_lookup(dso, name)` or the per-library wrappers `getsym_fauxmod`,
`getsym_fauxmodStudio`, and `getsym_fauxmodSdl` in `include/fauxmod/fauxmod.h`.
Call `fauxmod_stop()` during shutdown so the mixer thread exits cleanly.
