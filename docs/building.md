# Building

## Nix flake

The flake provides separate development shells for host and guest builds, plus
`wamrc` and `wasi-sdk` packages:

```sh
nix develop           # host library and tests
nix develop .#guest   # guest modules; exports WASI_SDK and WAMRC
nix develop .#full    # combined host and guest toolchain
```

Downstream flakes can build the host library with `mkFauxmod`, also exposed on `overlays.default`:

```nix
fauxmod.lib.${system}.mkFauxmod {
  fmodSdk = /path/to/fmodstudioapi20315html5.zip;
}
```

## Host and Switch libraries

Initialize `third_party/wamr`, then configure for Linux, Switch 1 (`libnx`), or
Switch 2 (`libounce`):

```sh
git submodule update --init third_party/wamr

# Linux
cmake -S . -B build -G Ninja \
  -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi20315html5.zip
cmake --build build

# Switch 1 (libnx)
DEVKITPRO=/opt/devkitpro cmake -S . -B build-horiz-nx -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake \
  -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi20315html5.zip
cmake --build build-horiz-nx

# Switch 2 (libounce)
DEVKITPRO=/opt/devkitpro cmake -S . -B build-horiz-ounce -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/libounce/cmake/Switch2.cmake \
  -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi20315html5.zip
cmake --build build-horiz-ounce
```

`-DFAUXMOD_FMOD_SDK` extracts headers from an FMOD Studio SDK `.zip` or
`.tar.gz` and selects the 1.10 or 2.x host ABI and Linux SONAME. Linux builds
emit `libfauxmod.{so,a}` with `libfmod*`, `libfmodstudio*`, and `libfmod_SDL*`
symlinks; Switch builds emit `libfauxmod.a` and `libwamr_horiz.a`, both of which
link into the `.nro`.

| Option | Default | Notes |
|---|---|---|
| `FAUXMOD_FMOD_SDK` | required | Path to vendor FMOD Studio SDK archive |
| `FAUXMOD_SDL` | `ON` | Compile built-in SDL3 output plugin |
| `FAUXMOD_WAMR_DIR` | `third_party/wamr` | WAMR source checkout |
| `FAUXMOD_BUILD_TESTS` | `OFF` | Build unit and smoke test binaries |
| `FAUXMOD_HORIZ` | auto on Switch | Build static Horizon archives |
| `FAUXMOD_SDL3_INCLUDE_DIRS` | auto | SDL3 header dirs when `pkg-config` is unavailable |
| `FAUXMOD_SDL3_PREFIX_HEADER` | empty | Header force-included into `fauxmod_SDL.c` |

## Guest module

`guest/Makefile` compiles the guest shims against an FMOD HTML5 SDK archive and
links `guest/build/fmod<flavor>.faux.{wasm,aot}`:

```sh
# FMOD 2.03 / 2.04 with threads and SIMD128 overrides -> fmod203st.faux.{wasm,aot}
make -C guest \
  SDK_ARCHIVE=/path/to/fmodstudioapi20315html5.zip \
  WASI_SDK=/path/to/wasi-sdk \
  WAMRC=/path/to/wamrc \
  THREADS=1 SIMD=1 AOT=1

# FMOD 1.10 / 2.02 single-threaded with SIMD128 -> fmod110s.faux.{wasm,aot}
make -C guest \
  SDK_ARCHIVE=/path/to/fmodstudioapi11020html5.zip \
  WASI_SDK=/path/to/wasi-sdk \
  WAMRC=/path/to/wamrc \
  SIMD=1 AOT=1
```

`VER` is inferred from `SDK_ARCHIVE` unless set explicitly.
`THREADS=1` targets `wasm32-wasip1-threads` on 2.03 and 2.04.
`SIMD=1` enables `-msimd128` bitcode codegen on 1.10/2.02, and enables
AOT SIMD plus the SIMD128 override on 2.03/2.04.
See `guest/Makefile` for `AOT_TARGET`, `AOT_CPU`, `MAX_MEMORY`, and output path overrides.
