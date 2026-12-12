# SPDX-License-Identifier: Zlib
# Static WASI LLVM 23 backend libraries (AArch64, X86, RISCV) consumed by wamrc.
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
wasiStdenvClang23NoLibcxx.mkDerivation (finalAttrs: {
  pname = "llvm-wasi";
  version = llvm23Version;
  __structuredAttrs = true;
  src = llvm23MonorepoSrc;
  patches = [ ./llvm-23-wasi.patch ];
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
    "-DLLVM_TARGETS_TO_BUILD=AArch64;X86;RISCV"
    "-DLLVM_HOST_TRIPLE=wasm32-unknown-wasip1"
    "-DLLVM_DEFAULT_TARGET_TRIPLE=wasm32-unknown-wasip1"
    "-DLLVM_ENABLE_PLUGINS=OFF"
    "-DLLVM_ENABLE_THREADS=OFF" "-DHAVE_PTHREAD_H=0" "-DLLVM_ENABLE_PIC=OFF"
    "-DLLVM_ENABLE_ZLIB=OFF" "-DLLVM_ENABLE_ZSTD=OFF" "-DLLVM_ENABLE_LIBXML2=OFF"
    "-DLLVM_ENABLE_LIBEDIT=OFF" "-DLLVM_ENABLE_TERMINFO=OFF" "-DLLVM_ENABLE_FFI=OFF"
    "-DLLVM_ENABLE_BACKTRACES=OFF" "-DLLVM_ENABLE_CRASH_OVERRIDES=OFF" "-DLLVM_ENABLE_UNWIND_TABLES=OFF"
    "-DLLVM_BUILD_STATIC=ON" "-DLLVM_LINK_LLVM_DYLIB=OFF"
    "-DLLVM_INCLUDE_TOOLS=ON" "-DLLVM_BUILD_TOOLS=OFF" "-DLLVM_INCLUDE_UTILS=OFF"
    "-DLLVM_INCLUDE_TESTS=OFF" "-DLLVM_INCLUDE_BENCHMARKS=OFF"
    "-DLLVM_INCLUDE_EXAMPLES=OFF" "-DLLVM_INCLUDE_DOCS=OFF"
  ];

  ninjaFlags = [
    "LLVMCore" "LLVMAnalysis" "LLVMPasses" "LLVMipo" "LLVMVectorize"
    "LLVMScalarOpts" "LLVMInstCombine" "LLVMAggressiveInstCombine" "LLVMTransformUtils"
    "LLVMBitWriter" "LLVMBitReader" "LLVMObject" "LLVMMC" "LLVMTarget"
    "LLVMTargetParser" "LLVMSupport" "LLVMProfileData"
    "LLVMAArch64CodeGen" "LLVMAArch64AsmParser" "LLVMAArch64Desc" "LLVMAArch64Info" "LLVMAArch64Utils"
    "LLVMX86CodeGen" "LLVMX86AsmParser" "LLVMX86Desc" "LLVMX86Info"
    "LLVMRISCVCodeGen" "LLVMRISCVAsmParser" "LLVMRISCVDesc" "LLVMRISCVInfo"
  ];

  installPhase = ''
    runHook preInstall

    mkdir -p "$out/lib"
    cmake -DCMAKE_INSTALL_COMPONENT=llvm-headers -P cmake_install.cmake
    cmake -DCMAKE_INSTALL_COMPONENT=cmake-exports -P cmake_install.cmake
    cp -a lib/libLLVM*.a "$out/lib/"

    for f in "$out"/lib/cmake/llvm/LLVMExports-*.cmake; do
      [ -f "$f" ] || continue
      awk -v libdir="$out/lib" '
        /^list\(APPEND _cmake_import_check_targets [^ ]+ \)$/ {
          target = $3
          if (system("test -f \"" libdir "/lib" target ".a\"") != 0) next
        }
        /^list\(APPEND _cmake_import_check_files_for_[^ ]+ / {
          target = $2
          sub(/^_cmake_import_check_files_for_/, "", target)
          if (system("test -f \"" libdir "/lib" target ".a\"") != 0) next
        }
        { print }
      ' "$f" > "$f.tmp"
      mv "$f.tmp" "$f"
    done

    runHook postInstall
  '';

  passthru.dev = finalAttrs.finalPackage;
  meta = {
    description = "Static WASI-targeted LLVM ${llvm23Version} AArch64, X86, and RISC-V libraries";
    platforms = lib.platforms.all;
  };
})
