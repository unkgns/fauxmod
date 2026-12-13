# SPDX-License-Identifier: Zlib
{ lib, pkgs, wasiPkgs, wasiStdenvClang23NoLibcxx, llvmWasi, libcxx23Wasi, wamr }:

let
  wasiCommonDefs = lib.concatStringsSep " " [
    "-D_WASI_EMULATED_MMAN" "-D_WASI_EMULATED_SIGNAL"
    "-D_WASI_EMULATED_PROCESS_CLOCKS" "-D_WASI_EMULATED_GETPID"
    "-ffunction-sections" "-fdata-sections"
  ];
  wasiLinkFlags = lib.concatStringsSep " " [
    "-lwasi-emulated-mman" "-lwasi-emulated-signal"
    "-lwasi-emulated-process-clocks" "-lwasi-emulated-getpid"
    "-Wl,--gc-sections" "-Wl,--strip-all" "-Wl,-z,stack-size=8388608"
  ];
in
(wasiPkgs.wamrc.override {
  stdenv = wasiStdenvClang23NoLibcxx;
  llvm_20 = llvmWasi;
}).overrideAttrs (old: {
  pname = "wamrc-wasm";
  src = wamr;
  patches = (old.patches or [ ]) ++ [ ./wamr-llvm-23.patch ./wamr-allocator-sig.patch ];
  __structuredAttrs = true;
  hardeningDisable = [ "all" ];
  dontFixup = true;

  preConfigure = ''
    export NIX_CXXSTDLIB_COMPILE_wasm32_unknown_wasip1="-cxx-isystem ${libcxx23Wasi}/include/c++/v1"
    export NIX_CXXSTDLIB_LINK_wasm32_unknown_wasip1="-L${libcxx23Wasi}/lib -lc++ -lc++abi"
    ${old.preConfigure or ""}
  '';

  nativeBuildInputs = (old.nativeBuildInputs or [ ]) ++ [ pkgs.ninja ];
  cmakeFlags = (old.cmakeFlags or [ ]) ++ [
    "-GNinja" "-DCMAKE_BUILD_TYPE=Release"
    "-DWAMR_BUILD_PLATFORM=wasi" "-DWAMR_BUILD_TARGET=WASM32"
    "-DCMAKE_C_FLAGS=${wasiCommonDefs}"
    "-DCMAKE_CXX_FLAGS=${wasiCommonDefs} -fno-exceptions -fno-rtti"
    "-DCMAKE_EXE_LINKER_FLAGS=${wasiLinkFlags}"
  ];

  meta = (old.meta or { }) // {
    description = "WAMR Ahead-of-Time compiler cross-compiled to wasm32-unknown-wasip1";
    platforms = lib.platforms.all;
  };
})
