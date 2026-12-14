# Building

## Nix development shells and packaging

The flake provides separate development shells for host and guest builds:

```sh
nix develop           # host library & tests (cmake, ninja, pkg-config, sdl3, python3)
nix develop .#guest   # guest modules (make, cmake, wamrc; exports WASI_SDK and WAMRC)
nix develop .#full    # combined host + guest toolchain
```

If using `direnv`, run `direnv allow` in the repository root to load the host
shell. Inside `.#guest` or `.#full`, `WASI_SDK` and `WAMRC` can be omitted from
`make -C guest` invocations.

Downstream Nix expressions can build the host library via `mkFauxmod` (also
exported by `overlays.default`):

```nix
fauxmod.lib.${system}.mkFauxmod {
  fmodSdk = /path/to/fmodstudioapi20315html5.zip;
}
```

## Host library

```sh
git submodule update --init third_party/wamr

cmake -S . -B build -G Ninja \
  -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi20315html5.zip
cmake --build build
```

`-DFAUXMOD_FMOD_SDK` takes any official FMOD Studio SDK `.zip` or `.tar.gz`
(1.10 sets `.so.10`; 2.02/2.03/2.04 set `.so.13`/`.so.14`/`.so.15`). CMake
extracts the headers into `<build>/fmod-sdk/` and builds `libfauxmod.{so,a}`
with `libfmod*`, `libfmodstudio*`, and `libfmod_SDL*` symlinks.

| Option | Default | Notes |
|---|---|---|
| `FAUXMOD_FMOD_SDK` | required | Path to vendor FMOD Studio SDK archive |
| `FAUXMOD_SDL` | `ON` | Include built-in SDL3 output plugin |
| `FAUXMOD_WAMR_DIR` | `third_party/wamr` | External WAMR checkout |
| `FAUXMOD_BUILD_TESTS` | `OFF` | Build unit and smoke test binaries |
| `FAUXMOD_HORIZ` | auto on Switch | Static Horizon OS build (`libfauxmod.a` + `libwamr_horiz.a`) |
| `FAUXMOD_SDL3_INCLUDE_DIRS` | auto | SDL3 header dirs when `pkg-config` is absent |
| `FAUXMOD_SDL3_PREFIX_HEADER` | empty | Prefix header force-included into `fauxmod_SDL.c` |

See [horizon.md](horizon.md) for Nintendo Switch cross-compilation.

## Guest module

Requires an FMOD HTML5 SDK archive, `wasi-sdk`, and `wamrc` (for `AOT=1`):

```sh
# FMOD 2.03 / 2.04 with SIMD128 overrides -> guest/build/fmod203st.faux.{wasm,aot}
make -C guest \
  SDK_ARCHIVE=/path/to/fmodstudioapi20315html5.zip \
  WASI_SDK=/path/to/wasi-sdk \
  WAMRC=/path/to/wamrc \
  THREADS=1 SIMD=1 AOT=1

# FMOD 2.03 / 2.04 (wasm32-wasip1-threads -> guest/build/fmod203t.faux.{wasm,aot})
make -C guest \
  SDK_ARCHIVE=/path/to/fmodstudioapi20315html5.zip \
  WASI_SDK=/path/to/wasi-sdk \
  WAMRC=/path/to/wamrc \
  THREADS=1 AOT=1

# FMOD 1.10 / 2.02 (single-threaded, SIMD128 -> guest/build/fmod110s.faux.{wasm,aot})
make -C guest \
  SDK_ARCHIVE=/path/to/fmodstudioapi11020html5.zip \
  WASI_SDK=/path/to/wasi-sdk \
  WAMRC=/path/to/wamrc \
  SIMD=1 AOT=1
```

Rename or copy the output to `fmod.faux.aot` (or keep its flavor name such as
`fmod203t.faux.aot`). See [../guest/README.md](../guest/README.md) for all
`guest/Makefile` variables.
