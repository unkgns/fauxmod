# SPDX-License-Identifier: Zlib
# Multicall LLVM 23 WASI binary (`llvm`) dispatching clang, clang++, wasm-ld, and llvm-nm.
{ lib, pkgs, wasiStdenvClang23NoLibcxx, llvm23MonorepoSrc, libcxx23Wasi }:

let
  llvm23Version = pkgs.llvmPackages_23.llvm.version;
  tblgen = pkgs.llvmPackages_23.tblgen;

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
wasiStdenvClang23NoLibcxx.mkDerivation {
  pname = "llvm-toolchain-wasi";
  version = llvm23Version;
  __structuredAttrs = true;
  src = llvm23MonorepoSrc;
  patches = [ ./llvm-23-wasi.patch ];

  postPatch = ''
    substituteInPlace llvm/tools/llvm-driver/CMakeLists.txt \
      --replace-fail 'target_link_libraries(llvm-driver PUBLIC LLVMDebuginfod)' ""
  '';

  nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.python3 tblgen ];
  hardeningDisable = [ "all" ];
  dontFixup = true;

  preConfigure = ''
    export NIX_CXXSTDLIB_COMPILE_wasm32_unknown_wasip1="-cxx-isystem ${libcxx23Wasi}/include/c++/v1"
    export NIX_CXXSTDLIB_LINK_wasm32_unknown_wasip1="-L${libcxx23Wasi}/lib -lc++ -lc++abi"
  '';

  cmakeDir = "../llvm";
  cmakeFlags = [
    "-GNinja" "-DUNIX=1" "-DWASI=1" "-DCMAKE_BUILD_TYPE=MinSizeRel"
    "-DCMAKE_C_FLAGS=${wasiCommonDefs}"
    "-DCMAKE_CXX_FLAGS=${wasiCommonDefs} -fno-exceptions -fno-rtti"
    "-DCMAKE_EXE_LINKER_FLAGS=${wasiLinkFlags}"
    "-DLLVM_NATIVE_TOOL_DIR=${tblgen}/bin"
    "-DLLVM_TABLEGEN=${tblgen}/bin/llvm-tblgen"
    "-DCLANG_TABLEGEN=${tblgen}/bin/clang-tblgen"
    "-DLLVM_TARGETS_TO_BUILD=WebAssembly"
    "-DLLVM_HOST_TRIPLE=wasm32-unknown-wasip1"
    "-DLLVM_DEFAULT_TARGET_TRIPLE=wasm32-unknown-wasip1"
    "-DLLVM_ENABLE_PROJECTS=clang;lld"
    "-DLLVM_TOOL_LLVM_DRIVER_BUILD=ON"
    "-DLLVM_DISTRIBUTION_COMPONENTS=llvm-driver;clang;lld;llvm-nm"
    "-DCLANG_LINKS_TO_CREATE=clang++"
    "-DLLD_SYMLINKS_TO_CREATE=wasm-ld"
    "-DLLVM_ENABLE_PLUGINS=OFF" "-DCLANG_PLUGIN_SUPPORT=OFF"
    "-DLLVM_ENABLE_THREADS=OFF" "-DHAVE_PTHREAD_H=0" "-DLLVM_ENABLE_PIC=OFF"
    "-DLLVM_ENABLE_ZLIB=OFF" "-DLLVM_ENABLE_ZSTD=OFF" "-DLLVM_ENABLE_LIBXML2=OFF"
    "-DLLVM_ENABLE_LIBEDIT=OFF" "-DLLVM_ENABLE_TERMINFO=OFF" "-DLLVM_ENABLE_FFI=OFF"
    "-DLLVM_ENABLE_BACKTRACES=OFF" "-DLLVM_ENABLE_CRASH_OVERRIDES=OFF" "-DLLVM_ENABLE_UNWIND_TABLES=OFF"
    "-DLLVM_BUILD_STATIC=ON" "-DLLVM_LINK_LLVM_DYLIB=OFF"
    "-DLLVM_INCLUDE_TOOLS=ON" "-DLLVM_BUILD_TOOLS=ON" "-DLLVM_INCLUDE_UTILS=OFF"
    "-DLLVM_INCLUDE_TESTS=OFF" "-DLLVM_INCLUDE_BENCHMARKS=OFF"
    "-DLLVM_INCLUDE_EXAMPLES=OFF" "-DLLVM_INCLUDE_DOCS=OFF"
    "-DCLANG_ENABLE_ARCMT=OFF" "-DCLANG_ENABLE_STATIC_ANALYZER=OFF" "-DCLANG_BUILD_TOOLS=ON"
  ];

  ninjaFlags = [ "llvm-driver" ];

  installPhase = ''
    runHook preInstall
    mkdir -p "$out/bin"
    llvm_bin=""
    for cand in bin/llvm bin/llvm.wasm; do
      if [ -e "$cand" ]; then llvm_bin="$(readlink -f "$cand")"; break; fi
    done
    if [ -z "$llvm_bin" ]; then
      echo "error: missing multicall llvm binary under $(pwd)/bin" >&2
      ls -la bin >&2
      exit 1
    fi
    cp "$llvm_bin" "$out/bin/llvm"
    for tool in clang clang++ lld wasm-ld llvm-nm; do
      ln -s llvm "$out/bin/$tool"
    done
    runHook postInstall
  '';

  meta = {
    description = "Multicall WebAssembly-targeted LLVM ${llvm23Version} driver (clang, wasm-ld, llvm-nm) for WASI";
    platforms = lib.platforms.all;
  };
}
