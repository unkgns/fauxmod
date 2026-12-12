# fauxmod tailor

Client-side browser builder compiling `fauxmod` guest WebAssembly (`.wasm`) and WAMR 2.4 Ahead-of-Time (`.aot`) modules locally from a user-supplied FMOD Studio HTML5 SDK archive (`fmodstudioapi*html5.zip` for FMOD `1.10`, `2.02`, `2.03`, and `2.04`).

`tailor` mounts a static `/nix/store` WASI virtual filesystem (`/nix/store/*`, `/run/current-system/sw/{bin,lib,include,share}`, `/bin/sh`) in a Web Worker and runs `guest/Makefile` via GNU Make 4.4.1, Toybox 0.8.15, One True Awk, multicall LLVM 23.1.5 (`clang`, `wasm-ld`, `llvm-nm`), and WAMR 2.4.6 (`wamrc`). No proprietary FMOD SDK files are bundled or uploaded.

## Layout

- `index.html`: Single-page UI (SDK archive inspector, flavor/AOT controls, EULA acknowledgement & license viewer, toolchain versions, live progress, console, `.faux.{wasm,aot}` downloads).
- `wasi.js`: Zero-dependency browser/Node WASI Preview 1 runtime (symlink-capable lazy VFS, parallel HTTP/2 sysroot prefetch with sync XHR fallback, `WebAssembly.compileStreaming` loader, synchronous `env.wasi_spawn` + POSIX `sh -c` kernel).
- `worker.js`: Web Worker layering selective FMOD HTML5 SDK `.zip` extraction, version/capability/EULA detection, and `guest/Makefile` builds on `wasi.js`.
- `nix/`: Self-contained WASI derivations (`clang-lld-wasi.nix`, `llvm-wasi.nix`, `wamrc-wasm.nix`, `sysroot.nix`, `pkgs/{toybox,nawk,gnumake}-wasm.nix`), declarative packager (`pack.nix` `mkWasiSystem` with `clang -E -M` prefetch closure and `system.json`), and `default.nix` (`wasi-system` and `tailor`).

## Building & Serving

Build the `tailor` site, the standalone `wasi-system`, or precompressed `.br`/`.gz` variants (all `store/*.wasm` binaries are stripped and optimized with `wasm-opt -Os` for `compileStreaming`):

```sh
nix build .#tailor                       # or .#tailor-precompressed
nix build .#wasi-system                  # or .#wasi-system-precompressed
nix develop .#tailor                     # dev shell: binaryen, brotli, cmake, jq, ninja, nodejs_22
nix build --file ./tailor/nix tailor --arg wamr /path/to/wamr
```

Serve `result/` with any static HTTP/HTTPS server (no COOP/COEP headers required; use `https://` on Safari so WebAssembly JIT stays enabled):

```sh
python3 -m http.server -d result 8080
```

## License

- Web builder, WASI runtime (`index.html`, `wasi.js`, `worker.js`, `nix/*.nix`), and `fauxmod` guest shims: [zlib License](../guest/LICENSE).
- Packaged WASI toolchain and userland components retain their upstream licenses under `license/`.
- Compiled guest modules (`*.wasm` / `*.aot`) statically link user-supplied FMOD HTML5 SDK libraries under the [FMOD EULA](https://www.fmod.com/legal).
