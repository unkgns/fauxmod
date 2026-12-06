# fauxmod

fauxmod `/fəʊmɒd/` is a wrapper that implements most FMOD Studio and some Core C/C++ API,
on top of vendor FMOD HTML5 (WebAssembly) libraries executed by an embedded
[WAMR](https://github.com/wasm-micro-runtime/wasm-micro-runtime) runtime.

fauxmod builds drop-in `libfmod`, `libfmodstudio`, and `libfmod_SDL` libraries on Linux
(`x86_64` / `aarch64`) and static archives for Nintendo Switch (`horiz`).

fauxmod requires an FMOD Studio HTML5 SDK archive to build.

## Documentation

- [docs/building.md](docs/building.md): host and guest builds, CMake options
- [docs/usage.md](docs/usage.md): module discovery, env vars, embedder API
- [docs/testing.md](docs/testing.md): unit tests, smoke harness, tools
- [docs/horizon.md](docs/horizon.md): Nintendo Switch (`horiz`) builds and linking
- [docs/architecture.md](docs/architecture.md): wire boundary, memory/handles, audio model
- [docs/fmod-symbols.md](docs/fmod-symbols.md): symbol coverage and 1.10 / 2.x differences
- [guest/README.md](guest/README.md): guest shims and `guest/Makefile` variables

## Acknowledgement

- [WAMR](https://github.com/wasm-micro-runtime/wasm-micro-runtime) for the embedded WebAssembly / AOT runtime.
- [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) for compiling and relinking the guest WebAssembly modules.
- [FMOD_SDL](https://github.com/flibitijibibo/FMOD_SDL) by flibitijibibo, which the SDL plugin is adapted from.
- devkitPro, `libnx`, `libounce` and kaiHEN for Nintendo Switch toolchain and platform support.
- [FMOD](https://www.fmod.com/) and its HTML5 SDK. fauxmod is an independent project, not affiliated with Firelight Technologies.
- LLMs were used to assist development of fauxmod.

## License

- Host runtime, ABI frontend, public headers, tests, and tools:
  [MIT License](LICENSE).
- Guest shims (`guest/`) and wire headers (`include/fauxmod_wire*`):
  [zlib License](guest/LICENSE).
- Third-party components retain their own licenses:
  - `src/core/fauxmod_SDL.c` (adapted from FMOD_SDL): zlib License.
  - `third_party/wamr`: `Apache-2.0 WITH LLVM-exception`.
- **FMOD SDK & built guest modules (`*.wasm` / `*.aot`)**: FMOD and FMOD Studio are
  proprietary software of Firelight Technologies Pty Ltd and are not distributed
  with this repository. You must obtain the FMOD SDK separately; any compiled guest
  module statically links vendor FMOD libraries and remains subject to the
  [FMOD End User License Agreement (EULA)](https://www.fmod.com/legal).
