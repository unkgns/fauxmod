# SPDX-License-Identifier: Zlib
{
  lib,
  pkgs,
  wasiPkgs,
  llvm23MonorepoSrc,
}:

let
  llvm23Version = pkgs.llvmPackages_23.llvm.version;
  clang23ResInclude = "${pkgs.llvmPackages_23.clang-unwrapped.lib}/lib/clang/${lib.versions.major llvm23Version}/include";

  bintoolsPrefix = wasiPkgs.stdenv.cc.bintools.targetPrefix;
  bintoolsBin = "${wasiPkgs.stdenv.cc.bintools.bintools_bin}/bin";
  llvmArBin = "${bintoolsBin}/${bintoolsPrefix}ar";
  llvmRanlibBin = "${bintoolsBin}/${bintoolsPrefix}ranlib";
  llvmNmBin = "${bintoolsBin}/${bintoolsPrefix}nm";

  clang23Bin = "${pkgs.llvmPackages_23.clang-unwrapped}/bin/clang";
  clangxx23Bin = "${pkgs.llvmPackages_23.clang-unwrapped}/bin/clang++";

  mkCompilerRt23 =
    { nameSuffix, targetTriple, threads }:
    let
      extraFlags = lib.optionalString threads "-matomics -mbulk-memory -pthread -mthread-model posix";
    in
    pkgs.stdenvNoCC.mkDerivation {
      pname = "compiler-rt-builtins-${nameSuffix}";
      version = llvm23Version;
      __structuredAttrs = true;
      src = llvm23MonorepoSrc;
      nativeBuildInputs = [ pkgs.cmake pkgs.ninja ];
      hardeningDisable = [ "all" ];
      dontFixup = true;
      cmakeDir = "../compiler-rt/lib/builtins";
      cmakeFlags = [
        "-GNinja" "-DCMAKE_SYSTEM_NAME=WASI" "-DCMAKE_SYSTEM_PROCESSOR=wasm32"
        "-DCMAKE_BUILD_TYPE=Release" "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"
        "-DCMAKE_C_COMPILER=${clang23Bin}" "-DCMAKE_CXX_COMPILER=${clangxx23Bin}" "-DCMAKE_ASM_COMPILER=${clang23Bin}"
        "-DCMAKE_AR=${llvmArBin}" "-DCMAKE_RANLIB=${llvmRanlibBin}" "-DCMAKE_NM=${llvmNmBin}"
        "-DCMAKE_C_COMPILER_TARGET=${targetTriple}" "-DCMAKE_CXX_COMPILER_TARGET=${targetTriple}" "-DCMAKE_ASM_COMPILER_TARGET=${targetTriple}"
        "-DCOMPILER_RT_BAREMETAL_BUILD=ON" "-DCOMPILER_RT_BUILD_XRAY=OFF" "-DCOMPILER_RT_INCLUDE_TESTS=OFF"
        "-DCOMPILER_RT_HAS_FPIC_FLAG=OFF" "-DCOMPILER_RT_ENABLE_IOS=OFF" "-DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON"
        "-DCOMPILER_RT_OS_DIR=wasi" "-DLLVM_CONFIG_PATH=${pkgs.llvmPackages_23.llvm.dev}/bin/llvm-config"
      ] ++ lib.optionals threads [
        "-DCMAKE_C_FLAGS=${extraFlags}" "-DCMAKE_CXX_FLAGS=${extraFlags}" "-DCMAKE_ASM_FLAGS=${extraFlags}"
      ];
      meta = {
        description = "LLVM ${llvm23Version} compiler-rt builtins for ${targetTriple}";
        platforms = lib.platforms.all;
      };
    };

  compilerRt23Wasi = mkCompilerRt23 { nameSuffix = "wasip1"; targetTriple = "wasm32-unknown-wasip1"; threads = false; };
  compilerRt23Threads = mkCompilerRt23 { nameSuffix = "wasip1-threads"; targetTriple = "wasm32-unknown-wasip1-threads"; threads = true; };

  wasilibcThreads = wasiPkgs.wasilibc.overrideAttrs (old: {
    pname = "wasilibc-threads";
    cmakeFlags =
      builtins.filter (f: !(lib.hasPrefix "-DTARGET_TRIPLE=" f || lib.hasPrefix "-DBUILTINS_LIB=" f)) (old.cmakeFlags or [ ])
      ++ [
        (lib.cmakeFeature "TARGET_TRIPLE" "wasm32-wasip1-threads")
        (lib.cmakeFeature "BUILTINS_LIB" "${compilerRt23Threads}/lib/wasi/libclang_rt.builtins-wasm32.a")
        (lib.cmakeBool "BUILD_SHARED" false)
      ];
    preFixup = "";
  });

  libcxx23PostPatch = ''
    substituteInPlace libcxx/include/__locale_dir/locale_base_api.h \
      --replace-fail '#    include <__locale_dir/locale_base_api/ibm.h>' \
                     $'#    if defined(__MVS__)\n#      include <__locale_dir/locale_base_api/ibm.h>\n#    endif'
  '';

  mkLibcxx23 =
    { nameSuffix, targetTriple, threads, libcOut, libcDev, libcSubdir, builtinsArchive }:
    let
      commonFlags =
        "--target=${targetTriple} --sysroot=${libcOut} -isystem ${libcDev}/include/${libcSubdir}"
        + lib.optionalString threads " -mthread-model posix -pthread -ftls-model=local-exec -matomics -mbulk-memory";
    in
    pkgs.stdenvNoCC.mkDerivation {
      pname = "libcxx-wasi-${nameSuffix}";
      version = llvm23Version;
      __structuredAttrs = true;
      src = llvm23MonorepoSrc;
      postPatch = libcxx23PostPatch;
      nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.python3 ];
      hardeningDisable = [ "all" ];
      dontFixup = true;
      cmakeDir = "../runtimes";
      cmakeFlags = [
        "-GNinja" "-DCMAKE_SYSTEM_NAME=WASI" "-DCMAKE_SYSTEM_PROCESSOR=wasm32" "-DUNIX=1"
        "-DCMAKE_BUILD_TYPE=Release" "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"
        "-DCMAKE_C_COMPILER_WORKS=ON" "-DCMAKE_CXX_COMPILER_WORKS=ON"
        "-DCMAKE_C_COMPILER=${clang23Bin}" "-DCMAKE_CXX_COMPILER=${clangxx23Bin}"
        "-DCMAKE_AR=${llvmArBin}" "-DCMAKE_RANLIB=${llvmRanlibBin}" "-DCMAKE_NM=${llvmNmBin}"
        "-DCMAKE_C_COMPILER_TARGET=${targetTriple}" "-DCMAKE_CXX_COMPILER_TARGET=${targetTriple}"
        "-DCMAKE_C_FLAGS=${commonFlags}" "-DCMAKE_CXX_FLAGS=${commonFlags}"
        "-DLLVM_ENABLE_RUNTIMES=libcxx;libcxxabi" "-DLIBCXX_ABI_VERSION=2"
        "-DLIBCXX_ENABLE_SHARED=OFF" "-DLIBCXX_ENABLE_STATIC=ON"
        "-DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=OFF" "-DLIBCXX_STATICALLY_LINK_ABI_IN_STATIC_LIBRARY=OFF"
        "-DLIBCXX_ENABLE_EXCEPTIONS=OFF" "-DLIBCXX_ENABLE_FILESYSTEM=ON" "-DLIBCXX_ENABLE_EXPERIMENTAL_LIBRARY=OFF"
        "-DLIBCXX_ENABLE_THREADS=ON" "-DLIBCXX_HAS_PTHREAD_API=ON" "-DLIBCXX_HAS_EXTERNAL_THREAD_API=OFF"
        "-DLIBCXX_HAS_MUSL_LIBC=OFF"
        "-DLIBCXX_USE_COMPILER_RT=ON" "-DLIBCXX_CXX_ABI=libcxxabi"
        "-DLIBCXX_INCLUDE_BENCHMARKS=OFF" "-DLIBCXX_INCLUDE_TESTS=OFF"
        "-DLIBCXXABI_ENABLE_SHARED=OFF" "-DLIBCXXABI_ENABLE_STATIC=ON" "-DLIBCXXABI_ENABLE_EXCEPTIONS=OFF"
        "-DLIBCXXABI_ENABLE_THREADS=ON" "-DLIBCXXABI_HAS_PTHREAD_API=ON"
        "-DLIBCXXABI_USE_LLVM_UNWINDER=OFF" "-DLIBCXXABI_USE_COMPILER_RT=ON"
        "-DLIBCXXABI_SILENT_TERMINATE=ON" "-DLIBCXXABI_INCLUDE_TESTS=OFF"
        "-DCOMPILER_RT_BUILTINS_LIBRARY=${builtinsArchive}"
      ];
      meta = {
        description = "LLVM ${llvm23Version} libc++/libc++abi for ${targetTriple}";
        platforms = lib.platforms.all;
      };
    };

  libcxx23Wasi = mkLibcxx23 {
    nameSuffix = "single"; targetTriple = "wasm32-unknown-wasip1"; threads = false;
    libcOut = wasiPkgs.wasilibc; libcDev = wasiPkgs.wasilibc.dev; libcSubdir = "wasm32-wasip1";
    builtinsArchive = "${compilerRt23Wasi}/lib/wasi/libclang_rt.builtins-wasm32.a";
  };

  libcxx23Threads = mkLibcxx23 {
    nameSuffix = "threads"; targetTriple = "wasm32-unknown-wasip1-threads"; threads = true;
    libcOut = wasilibcThreads; libcDev = wasilibcThreads.dev; libcSubdir = "wasm32-wasip1-threads";
    builtinsArchive = "${compilerRt23Threads}/lib/wasi/libclang_rt.builtins-wasm32.a";
  };

  wasiSysroot23 = pkgs.runCommand "wasi-sysroot-${llvm23Version}-wasilibc-${wasiPkgs.wasilibc.version}" { } ''
    clang_major="${lib.versions.major llvm23Version}"
    mkdir -p \
      "$out/share/wasi-sysroot/include/wasm32-wasip1" \
      "$out/share/wasi-sysroot/include/c++/v1" \
      "$out/share/wasi-sysroot/lib/wasm32-wasip1" \
      "$out/share/wasi-sysroot/lib/wasm32-wasip1-threads" \
      "$out/lib/clang/$clang_major/include" \
      "$out/lib/clang/$clang_major/lib/wasm32-unknown-wasip1" \
      "$out/lib/clang/$clang_major/lib/wasm32-unknown-wasip1-threads"

    cp -rL "${wasiPkgs.wasilibc.dev}/include/wasm32-wasip1/." "$out/share/wasi-sysroot/include/wasm32-wasip1/"
    chmod -R u+w "$out/share/wasi-sysroot/include"
    for alias in wasm32-wasi wasm32-wasip1-threads wasm32-wasi-threads; do
      ln -s wasm32-wasip1 "$out/share/wasi-sysroot/include/$alias"
    done
    cp -rL "${libcxx23Wasi}/include/c++/v1/." "$out/share/wasi-sysroot/include/c++/v1/"

    for f in crt1.o crt1-command.o crt1-reactor.o libc.a libm.a libpthread.a; do
      cp -L "${wasiPkgs.wasilibc}/lib/wasm32-wasip1/$f" "$out/share/wasi-sysroot/lib/wasm32-wasip1/"
      cp -L "${wasilibcThreads}/lib/wasm32-wasip1-threads/$f" "$out/share/wasi-sysroot/lib/wasm32-wasip1-threads/"
    done
    cp -L "${libcxx23Wasi}/lib/libc++.a" "${libcxx23Wasi}/lib/libc++abi.a" "$out/share/wasi-sysroot/lib/wasm32-wasip1/"
    cp -L "${libcxx23Threads}/lib/libc++.a" "${libcxx23Threads}/lib/libc++abi.a" "$out/share/wasi-sysroot/lib/wasm32-wasip1-threads/"
    ln -s wasm32-wasip1 "$out/share/wasi-sysroot/lib/wasm32-wasi"
    ln -s wasm32-wasip1-threads "$out/share/wasi-sysroot/lib/wasm32-wasi-threads"

    for f in "${clang23ResInclude}"/*; do
      [ -f "$f" ] || continue
      base="$(basename "$f")"
      if [[ "$base" =~ ^(__stddef|__stdarg|std|limits|float|inttypes|iso646|varargs|vadefs|tgmath|unwind|wasm_).*\.(h|modulemap)$ ]]; then
        cp -L "$f" "$out/lib/clang/$clang_major/include/$base"
      fi
    done

    cp -L "${compilerRt23Wasi}/lib/wasi/libclang_rt.builtins-wasm32.a" \
      "$out/lib/clang/$clang_major/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a"
    ln -s wasm32-unknown-wasip1 "$out/lib/clang/$clang_major/lib/wasm32-unknown-wasi"
    cp -L "${compilerRt23Threads}/lib/wasi/libclang_rt.builtins-wasm32.a" \
      "$out/lib/clang/$clang_major/lib/wasm32-unknown-wasip1-threads/libclang_rt.builtins.a"
    ln -s wasm32-unknown-wasip1-threads "$out/lib/clang/$clang_major/lib/wasm32-unknown-wasi-threads"
  '';
in
{
  inherit
    compilerRt23Wasi
    compilerRt23Threads
    wasilibcThreads
    libcxx23Wasi
    libcxx23Threads
    wasiSysroot23
    ;
}
