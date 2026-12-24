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

- `fauxmod_wasi_read_test`: WASI preview1 descriptor table, path confinement,
  and 64 KiB read-ahead under concurrent readers.
- `fauxmod_wire_boundary_test`: wire type traits, synthetic parameter handles,
  and `FMOD_Studio_ParseID`.
- `fauxmod_thread_model_test`: API lock tracking, failed-startup rollback, and
  multi-thread WAMR / `LockDSP` serialization when given a guest module.
- `fauxmod_output_plugin_test`: host `MIX_DIRECT` output plugin registration,
  `readfrommixer` ring draining, and frame-aligned drops.

## Smoke harness

`fauxmod_smoke` loads `.bank` files from a directory through a guest
`.faux.aot` or `.faux.wasm`, exercising WASI file reads, `LoadBankMemory`,
discovered events and parameters, C++ `ChannelControl`, `userdata` reclamation,
and mixed PCM output:

```sh
./build/test/fauxmod_smoke \
  ./guest/build/fmod203st.faux.aot \
  /path/to/banks_dir \
  0x00020315
```

Pass `auto` as the module argument to exercise default module discovery, or
configure CMake with `-DFAUXMOD_TEST_MODULE=/path/to/module.faux.aot` to include
`fauxmod_smoke` in `ctest` against `test/fixtures/banks/`. See `test/smoke.cpp`
for `FAUXMOD_*` environment overrides.

## Tools

- `tools/gen_test_wavs.py`: generates the CC0 PCM `.wav` fixtures used by the
  `test/fixtures/fspro/` test bank project.
- `tools/wasmscan.py`: inspects WASM sections, memory limits, imports, exports,
  and opcode prefixes.
- `tools/symbol_inventory.py`: compares .NET assembly FMOD P/Invoke imports
  against `src/abi/` and guest export lists.
- `tools/bench_fmod.py`: benchmarks bank loading, API round-trips, and mixer
  throughput across native FMOD and WAMR guest modules.
