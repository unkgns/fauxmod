# Guest Module

Sources here compile for `wasm32-wasi` or `wasm32-wasip1-threads` and link with
an FMOD HTML5 SDK archive into `guest/build/fmod<flavor>.faux.{wasm,aot}`:

- `fauxmod_guest_shim.c`: stubs for runtime symbols referenced by vendor HTML5
  objects (`emscripten_*`, 2.04 `bsem_*`, 64-bit ST atomics, `gettid`, `usleep`).
- `fauxmod_guest_driver.cpp`: `MIX_DIRECT` output plugin (`readfrommixer`),
  POSIX/WASI `FMOD_System_SetFileSystem` callbacks, and the guest mixer
  `pthread` on threaded builds.
- `fauxmod_guest_wire.cpp`: C++20 `faux_wire_*` adapter compiled against the
  extracted vendor `<fmod.h>` / `<fmod_studio.h>` headers.
- `override/`: optional link-time overrides (`--allow-multiple-definition`),
  including WebAssembly SIMD128 (`-msimd128`) Xiph BSD 3-Clause Vorbis/Tremor
  IMDCT & stereo coupling (`vorbis_mdct.c`) for FMOD `203` and `204` (`SIMD=1`).

## Make configs

```sh
make -C guest \
  SDK_ARCHIVE=/path/to/fmodstudioapi20315html5.zip \
  WASI_SDK=/path/to/wasi-sdk \
  WAMRC=/path/to/wamrc \
  THREADS=1 AOT=1
```

| Variable | Default | Notes |
|---|---|---|
| `SDK_ARCHIVE` | required | Vendor FMOD HTML5 SDK `.zip` |
| `WASI_SDK` | required | `wasi-sdk` root (or set `CLANG`, `CLANGXX`, `NM`, `SYSROOT`) |
| `WAMRC` | if `AOT=1` | `wamrc` AOT compiler binary |
| `VER` | from archive | SDK version: `110`, `202`, `203`, or `204` |
| `THREADS` | `0` | `1` for `wasm32-wasip1-threads` shared memory (`203`, `204`) |
| `SIMD` | `0` | `1` for `-msimd128` builds (`110`/`202` bitcode, or `203`/`204` SIMD128 overrides) |
| `AOT` | `0` | `1` to also build `fmod<flavor>.faux.aot` |
| `MAX_MEMORY` | `134217728` | Fixed linear memory in bytes (multiple of 65536) |
| `AOT_TARGET` | `aarch64` | `wamrc --target` |
| `AOT_CPU` | `cortex-a57` | `wamrc --cpu` |
| `OUT` | `guest/build` | Output directory |

## License

The guest shim sources in this directory are licensed under
the [zlib License](LICENSE), except `override/vorbis_mdct.c` which is licensed under
the Xiph.Org Foundation [BSD 3-Clause License](LICENSE).
However, any compiled guest module (`fmod*.faux.wasm` / `fmod*.faux.aot`) statically links proprietary FMOD HTML5 SDK
libraries and remains subject to the [FMOD End User License Agreement (EULA)](https://www.fmod.com/legal)
(including its licensing, attribution, and redistribution terms).
