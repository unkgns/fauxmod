# Testing

## Unit tests

Configure with `-DFAUXMOD_BUILD_TESTS=ON` and run `ctest`:

```sh
cmake -S . -B build -G Ninja \
  -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi20315html5.zip \
  -DFAUXMOD_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

This runs four unit/boundary tests:

- `fauxmod_wasi_read_test`: WASI preview1 fd table, path resolution, and 64 KiB
  read-ahead under concurrent readers.
- `fauxmod_wire_boundary_test`: compile-time wire/handle type checks,
  `fauxmod_lookup`, and pre-start handle/GUID behavior.
- `fauxmod_thread_model_test`: API lock tracking, startup failure rollback, and
  (when given a guest module via `-DFAUXMOD_TEST_MODULE=...` or `FAUXMOD_MODULE`)
  multi-host-thread WAMR cluster and `LockDSP` serialization checks.
- `fauxmod_sdl_queue_test`: built-in `FMOD_SDL` SDL3 output plugin.

## Smoke test

`fauxmod_smoke` discovers `.bank` files in `<banks_dir>`, loads them through a
guest `.wasm` or `.aot` (exercising both WASI file loading and `LoadBankMemory`
`LOAD_MEMORY_POINT`), discovers events and writable parameters, and verifies
Core/Studio calls, C++ `ChannelControl`, userdata reclamation, and mixed PCM:

```sh
SDL_AUDIODRIVER=dummy ./build/test/fauxmod_smoke \
  ./guest/build/fmod203t.aot \
  /path/to/banks_dir \
  0x00020315
```

Pass `auto` instead of a module path (with `FAUXMOD_MODULE` unset and
`fmod.aot` in the working directory) to test automatic module discovery.

To also run `fauxmod_smoke` via `ctest`, pass `-DFAUXMOD_TEST_MODULE=...`;
`ctest` uses the bundled 1.10 bank fixture in `test/fixtures/banks/` by default,
or pass `-DFAUXMOD_TEST_BANKS=/path/to/banks_dir` to override it.

Optional environment variables:

- `FAUXMOD_ALL_BANKS=1`: load every `.bank` in `<banks_dir>` (default loads
  master + strings banks plus up to 2 smallest secondary banks).
- `FAUXMOD_PLAY_EVENT`, `FAUXMOD_LOOP_EVENT`, `FAUXMOD_PARAM_EVENT` /
  `FAUXMOD_PARAM_NAME`: override auto-discovered events/parameters.
- `FAUXMOD_REQUIRE_SUSTAIN=1`: fail if no sustain-point/cue event is found
  (otherwise skipped).
- `FAUXMOD_THREADED=1`: run concurrent background API stress alongside updates.
- `FAUXMOD_SKIP_RELEASE=1`: skip `UnloadAll` / `System_Release` at teardown.

## Tools

- `tools/gen_test_wavs.py [--out DIR]`: generates synthetic PCM `.wav` tones
  (`oneshot_tone.wav`, `loop_tone.wav`, CC0-1.0) used by the FMOD Studio 1.10
  test bank fixture in `test/fixtures/fspro/`.
- `tools/wasmscan.py <file.wasm> [--exports-only]`: prints WASM sections,
  memory limits, imports, exports, and opcode-prefix hints.
- `tools/symbol_inventory.py --consumer /path/to/App.dll`: audits FMOD P/Invoke
  imports of one or more .NET assemblies (or `ilspycmd --ilcode` dumps) against
  `src/abi/` and `guest/build/fmod{110s,202s,203t,204t}.exports`.
- `tools/bench_fmod.py --build --banks <banks_dir> --sdk20 <fmod_linux_sdk>`:
  compares bank load, API round-trip, and mixer time across a native FMOD 2.x
  SDK and WAMR guest backends, enforcing cross-backend bank event-count and
  event-selection parity (`--quick` for fast smoke runs; optional `--api-event`
  and `--mix-event`).
