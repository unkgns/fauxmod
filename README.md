# fauxmod

fauxmod (/fəʊmɒd/) is a wrapper that implements the FMOD Studio and Core C/C++ API on top of
vendor FMOD HTML5 WebAssembly libraries running in an embedded
[WAMR](https://github.com/wasm-micro-runtime/wasm-micro-runtime).

fauxmod builds `libfmod`, `libfmodstudio`, and `libfmod_SDL` shared libraries on
Linux and static archives for Nintendo Switch 1/2. Building requires an FMOD
Studio SDK archive for headers.

## Documentation

- [docs/building.md](docs/building.md): Nix flake, Linux and Switch CMake builds, and guest `Makefile`
- [docs/usage.md](docs/usage.md): module discovery, environment variables, and C embedder API
- [docs/testing.md](docs/testing.md): unit tests, smoke harness, and inspection tools
- [docs/architecture.md](docs/architecture.md): host/guest split, wire boundary, memory, and audio threading
- [docs/fmod-symbols.md](docs/fmod-symbols.md): API coverage and FMOD 1.10 / 2.x mapping

## Acknowledgement

- [WAMR](https://github.com/wasm-micro-runtime/wasm-micro-runtime) for the embedded WebAssembly and AOT runtime.
- [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) for compiling and relinking guest modules.
- [FMOD_SDL](https://github.com/flibitijibibo/FMOD_SDL) by flibitijibibo, from which `src/core/fauxmod_SDL.c` is adapted.
- Xiph.Org Foundation `libvorbis` and `Tremor`, from which `guest/override/vorbis_mdct.c` is derived.
- devkitPro, `libnx`, `libounce`, and kaiHEN for Nintendo Switch toolchain and platform support.
- [FMOD](https://www.fmod.com/) and their HTML5 SDK.
- LLMs were used to assist development of fauxmod.

## License & Redistribution

- Host runtime, ABI wrapper, public headers, tests, and tools: [MIT License](LICENSE).
- Guest shims and wire headers: [zlib License](guest/LICENSE).
- Third-party and derived components retain their own licenses.

FMOD and FMOD Studio are trademarks and proprietary software of Firelight Technologies Pty Ltd. fauxmod is an independent compatibility project and is not affiliated with or endorsed by Firelight Technologies Pty Ltd.

### Host

Because the fauxmod ABI wrapper compiles against FMOD C/C++ headers, we do not release prebuilt binaries. Integrators should only bundle fauxmod with a specific target application, and strip debug info from fauxmod.

### Guest

Guest modules contain FMOD code and remain subject to the [FMOD EULA](https://www.fmod.com/legal); do **not** redistribute guest modules standalone.
