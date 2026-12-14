# SPDX-License-Identifier: MIT
{
  lib,
  pkgs,
  llvmPackages ? pkgs.llvmPackages_23,
  pkgsWasip1 ? pkgs.pkgsCross.wasm32-wasip1,
}:

let
  llvmVersion = llvmPackages.llvm.version;
  clangMajor = lib.versions.major llvmVersion;
  clangUnwrapped = llvmPackages.clang-unwrapped;
  inherit (llvmPackages) lld llvm;

  bintoolsPrefix = pkgsWasip1.stdenv.cc.bintools.targetPrefix;
  bintoolsBin = "${pkgsWasip1.stdenv.cc.bintools.bintools_bin}/bin";
  llvmArBin = "${bintoolsBin}/${bintoolsPrefix}ar";
  llvmRanlibBin = "${bintoolsBin}/${bintoolsPrefix}ranlib";
  llvmNmBin = "${bintoolsBin}/${bintoolsPrefix}nm";

  clangBin = "${clangUnwrapped}/bin/clang";
  clangxxBin = "${clangUnwrapped}/bin/clang++";

  threadFlags = "-matomics -mbulk-memory -pthread -mthread-model posix";

  wasip1Threads = rec {
    compiler-rt = pkgs.stdenvNoCC.mkDerivation {
      pname = "compiler-rt-builtins-wasip1-threads";
      version = llvmVersion;
      __structuredAttrs = true;
      inherit (pkgsWasip1.llvmPackages.compiler-rt) src;
      sourceRoot = "${pkgsWasip1.llvmPackages.compiler-rt.src.name}/compiler-rt";
      nativeBuildInputs = [
        pkgs.cmake
        pkgs.ninja
      ];
      hardeningDisable = [ "all" ];
      dontFixup = true;
      cmakeDir = "../lib/builtins";
      cmakeFlags = [
        "-GNinja"
        "-DCMAKE_SYSTEM_NAME=WASI"
        "-DCMAKE_SYSTEM_PROCESSOR=wasm32"
        "-DCMAKE_BUILD_TYPE=Release"
        "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"
        "-DCMAKE_C_COMPILER=${clangBin}"
        "-DCMAKE_CXX_COMPILER=${clangxxBin}"
        "-DCMAKE_ASM_COMPILER=${clangBin}"
        "-DCMAKE_AR=${llvmArBin}"
        "-DCMAKE_RANLIB=${llvmRanlibBin}"
        "-DCMAKE_NM=${llvmNmBin}"
        "-DCMAKE_C_COMPILER_TARGET=wasm32-unknown-wasip1-threads"
        "-DCMAKE_CXX_COMPILER_TARGET=wasm32-unknown-wasip1-threads"
        "-DCMAKE_ASM_COMPILER_TARGET=wasm32-unknown-wasip1-threads"
        "-DCMAKE_C_FLAGS=${threadFlags}"
        "-DCMAKE_CXX_FLAGS=${threadFlags}"
        "-DCMAKE_ASM_FLAGS=${threadFlags}"
        "-DCOMPILER_RT_BAREMETAL_BUILD=ON"
        "-DCOMPILER_RT_BUILD_XRAY=OFF"
        "-DCOMPILER_RT_INCLUDE_TESTS=OFF"
        "-DCOMPILER_RT_HAS_FPIC_FLAG=OFF"
        "-DCOMPILER_RT_ENABLE_IOS=OFF"
        "-DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON"
        "-DCOMPILER_RT_OS_DIR=wasi"
        "-DLLVM_CONFIG_PATH=${llvm.dev}/bin/llvm-config"
      ];
    };

    wasilibc = pkgsWasip1.wasilibc.overrideAttrs (old: {
      pname = "wasilibc-threads";
      cmakeFlags =
        builtins.filter (f: !(lib.hasPrefix "-DTARGET_TRIPLE=" f || lib.hasPrefix "-DBUILTINS_LIB=" f)) (
          old.cmakeFlags or [ ]
        )
        ++ [
          (lib.cmakeFeature "TARGET_TRIPLE" "wasm32-wasip1-threads")
          (lib.cmakeFeature "BUILTINS_LIB" "${compiler-rt}/lib/wasi/libclang_rt.builtins-wasm32.a")
          (lib.cmakeBool "BUILD_SHARED" false)
        ];
      preFixup = "";
    });

    libcxx =
      let
        flags =
          "--target=wasm32-unknown-wasip1-threads --sysroot=${wasilibc}"
          + " -isystem ${wasilibc.dev}/include/wasm32-wasip1-threads"
          + " -mthread-model posix -pthread -ftls-model=local-exec -matomics -mbulk-memory";
      in
      pkgs.stdenvNoCC.mkDerivation {
        pname = "libcxx-wasip1-threads";
        version = llvmVersion;
        __structuredAttrs = true;
        inherit (pkgsWasip1.llvmPackages.libcxx) src;
        postPatch = ''
          cd runtimes
        '';
        nativeBuildInputs = [
          pkgs.cmake
          pkgs.ninja
          pkgs.python3
        ];
        hardeningDisable = [ "all" ];
        dontFixup = true;
        cmakeFlags = [
          "-GNinja"
          "-DCMAKE_SYSTEM_NAME=WASI"
          "-DCMAKE_SYSTEM_PROCESSOR=wasm32"
          "-DUNIX=1"
          "-DCMAKE_BUILD_TYPE=Release"
          "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"
          "-DCMAKE_C_COMPILER_WORKS=ON"
          "-DCMAKE_CXX_COMPILER_WORKS=ON"
          "-DCMAKE_C_COMPILER=${clangBin}"
          "-DCMAKE_CXX_COMPILER=${clangxxBin}"
          "-DCMAKE_AR=${llvmArBin}"
          "-DCMAKE_RANLIB=${llvmRanlibBin}"
          "-DCMAKE_NM=${llvmNmBin}"
          "-DCMAKE_C_COMPILER_TARGET=wasm32-unknown-wasip1-threads"
          "-DCMAKE_CXX_COMPILER_TARGET=wasm32-unknown-wasip1-threads"
          "-DCMAKE_C_FLAGS=${flags}"
          "-DCMAKE_CXX_FLAGS=${flags}"
          "-DLLVM_ENABLE_RUNTIMES=libcxx;libcxxabi"
          "-DLIBCXX_ENABLE_SHARED=OFF"
          "-DLIBCXX_ENABLE_STATIC=ON"
          "-DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=OFF"
          "-DLIBCXX_STATICALLY_LINK_ABI_IN_STATIC_LIBRARY=OFF"
          "-DLIBCXX_ENABLE_EXCEPTIONS=OFF"
          "-DLIBCXX_ENABLE_FILESYSTEM=ON"
          "-DLIBCXX_ENABLE_EXPERIMENTAL_LIBRARY=OFF"
          "-DLIBCXX_ENABLE_THREADS=ON"
          "-DLIBCXX_HAS_PTHREAD_API=ON"
          "-DLIBCXX_HAS_EXTERNAL_THREAD_API=OFF"
          "-DLIBCXX_HAS_MUSL_LIBC=ON"
          "-DLIBCXX_USE_COMPILER_RT=ON"
          "-DLIBCXX_CXX_ABI=libcxxabi"
          "-DLIBCXX_INCLUDE_BENCHMARKS=OFF"
          "-DLIBCXX_INCLUDE_TESTS=OFF"
          "-DLIBCXXABI_ENABLE_SHARED=OFF"
          "-DLIBCXXABI_ENABLE_STATIC=ON"
          "-DLIBCXXABI_ENABLE_EXCEPTIONS=OFF"
          "-DLIBCXXABI_ENABLE_THREADS=ON"
          "-DLIBCXXABI_HAS_PTHREAD_API=ON"
          "-DLIBCXXABI_USE_LLVM_UNWINDER=OFF"
          "-DLIBCXXABI_USE_COMPILER_RT=ON"
          "-DLIBCXXABI_SILENT_TERMINATE=ON"
          "-DLIBCXXABI_INCLUDE_TESTS=OFF"
          "-DCOMPILER_RT_BUILTINS_LIBRARY=${compiler-rt}/lib/wasi/libclang_rt.builtins-wasm32.a"
        ];
      };
  };
in
pkgs.runCommand "fauxmod-wasi-sdk-${llvmVersion}"
  {
    pname = "fauxmod-wasi-sdk";
    version = llvmVersion;
    meta = {
      description = "Host WASI SDK (${llvmVersion}) with wasip1 and wasip1-threads C/C++ sysroots";
      platforms = lib.platforms.unix;
    };
  }
  ''
    mkdir -p \
      "$out/bin" \
      "$out/share/wasi-sysroot/include/c++/v1" \
      "$out/share/wasi-sysroot/include/wasm32-wasip1/c++/v1" \
      "$out/share/wasi-sysroot/include/wasm32-wasip1-threads/c++/v1" \
      "$out/share/wasi-sysroot/lib/wasm32-wasip1" \
      "$out/share/wasi-sysroot/lib/wasm32-wasip1-threads" \
      "$out/lib/clang/${clangMajor}/lib/wasm32-unknown-wasip1" \
      "$out/lib/clang/${clangMajor}/lib/wasm32-unknown-wasip1-threads"

    cp -rL "${pkgsWasip1.wasilibc.dev}/include/wasm32-wasip1/." "$out/share/wasi-sysroot/include/wasm32-wasip1/"
    cp -rL "${wasip1Threads.wasilibc.dev}/include/wasm32-wasip1-threads/." "$out/share/wasi-sysroot/include/wasm32-wasip1-threads/"
    cp -rL "${wasip1Threads.libcxx}/include/c++/v1/." "$out/share/wasi-sysroot/include/c++/v1/"
    chmod -R u+w "$out/share/wasi-sysroot/include"
    rm -f "$out/share/wasi-sysroot/include/c++/v1/__config_site"
    ln -s "${pkgsWasip1.llvmPackages.libcxx.dev}/include/c++/v1/__config_site" \
      "$out/share/wasi-sysroot/include/wasm32-wasip1/c++/v1/__config_site"
    ln -s "${wasip1Threads.libcxx}/include/c++/v1/__config_site" \
      "$out/share/wasi-sysroot/include/wasm32-wasip1-threads/c++/v1/__config_site"
    ln -s wasm32-wasip1 "$out/share/wasi-sysroot/include/wasm32-wasi"
    ln -s wasm32-wasip1-threads "$out/share/wasi-sysroot/include/wasm32-wasi-threads"

    for f in crt1.o crt1-command.o crt1-reactor.o libc.a libm.a libpthread.a; do
      ln -s "${pkgsWasip1.wasilibc}/lib/wasm32-wasip1/$f" "$out/share/wasi-sysroot/lib/wasm32-wasip1/$f"
      ln -s "${wasip1Threads.wasilibc}/lib/wasm32-wasip1-threads/$f" "$out/share/wasi-sysroot/lib/wasm32-wasip1-threads/$f"
    done
    for f in libc++.a libc++abi.a; do
      ln -s "${pkgsWasip1.llvmPackages.libcxx}/lib/$f" "$out/share/wasi-sysroot/lib/wasm32-wasip1/$f"
      ln -s "${wasip1Threads.libcxx}/lib/$f" "$out/share/wasi-sysroot/lib/wasm32-wasip1-threads/$f"
    done
    ln -s wasm32-wasip1 "$out/share/wasi-sysroot/lib/wasm32-wasi"
    ln -s wasm32-wasip1-threads "$out/share/wasi-sysroot/lib/wasm32-wasi-threads"

    ln -s "${clangUnwrapped.lib}/lib/clang/${clangMajor}/include" "$out/lib/clang/${clangMajor}/include"
    ln -s "${pkgsWasip1.llvmPackages.compiler-rt}/lib/wasip1/libclang_rt.builtins-wasm32.a" \
      "$out/lib/clang/${clangMajor}/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a"
    ln -s wasm32-unknown-wasip1 "$out/lib/clang/${clangMajor}/lib/wasm32-unknown-wasi"
    ln -s "${wasip1Threads.compiler-rt}/lib/wasi/libclang_rt.builtins-wasm32.a" \
      "$out/lib/clang/${clangMajor}/lib/wasm32-unknown-wasip1-threads/libclang_rt.builtins.a"
    ln -s wasm32-unknown-wasip1-threads "$out/lib/clang/${clangMajor}/lib/wasm32-unknown-wasi-threads"

    ln -s "${lld}/bin/wasm-ld" "$out/bin/wasm-ld"
    ln -s "${lld}/bin/ld.wasm" "$out/bin/ld.wasm"

    for tool in \
      llvm-ar llvm-dwarfdump llvm-nm llvm-objcopy llvm-objdump \
      llvm-ranlib llvm-readelf llvm-readobj llvm-size llvm-strings llvm-strip
    do
      if [ -x "${llvm}/bin/$tool" ]; then
        ln -s "${llvm}/bin/$tool" "$out/bin/$tool"
      fi
    done

    for short in ar nm objcopy objdump ranlib readelf size strings strip; do
      if [ -e "$out/bin/llvm-$short" ]; then
        ln -s "llvm-$short" "$out/bin/$short"
      fi
    done

    cat > "$out/bin/wasi-sdk.cfg" <<EOF
    --target=wasm32-wasip1
    --sysroot=$out/share/wasi-sysroot
    -resource-dir=$out/lib/clang/${clangMajor}
    -B$out/bin
    EOF

    cat > "$out/bin/clang" <<EOF
    #!${pkgs.runtimeShell}
    exec "${clangUnwrapped}/bin/clang" --config="$out/bin/wasi-sdk.cfg" "\$@"
    EOF
    chmod +x "$out/bin/clang"

    cat > "$out/bin/clang++" <<EOF
    #!${pkgs.runtimeShell}
    exec "${clangUnwrapped}/bin/clang++" --config="$out/bin/wasi-sdk.cfg" "\$@"
    EOF
    chmod +x "$out/bin/clang++"
  ''
