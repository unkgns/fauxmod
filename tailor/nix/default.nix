# SPDX-License-Identifier: Zlib
{
  pkgs ? import <nixpkgs> { },
  wamr ? builtins.fetchTree {
    type = "github";
    owner = "unkgns";
    repo = "wamr";
    rev = "4412ec048294b088562ba811de95f45a7c0175fe";
    narHash = "sha256-+AonIUN5ejtNiYcF4t57sWEhvAy/BNrAKSD/u03JHvQ=";
  },
  precompress ? [ ],
}:

let
  inherit (pkgs) lib;
  wasiPkgs = pkgs.pkgsCross.wasi32;

  llvm23MonorepoSrc = pkgs.fetchFromGitHub {
    owner = "llvm";
    repo = "llvm-project";
    rev = "llvmorg-23.1.5";
    hash = "sha256-CeCwHrT0xHr4aL+X57yYAETIkcZIoNRFXj/gF0Qkpc8=";
  };

  sysroot = import ./sysroot.nix {
    inherit lib pkgs wasiPkgs llvm23MonorepoSrc;
  };

  wasiStdenvClang23NoLibcxx = wasiPkgs.overrideCC wasiPkgs.stdenv (
    wasiPkgs.stdenv.cc.override {
      cc = pkgs.llvmPackages_23.clang-unwrapped;
      libcxx = null;
    }
  );

  toyboxWasm = import ./pkgs/toybox-wasm.nix { inherit lib pkgs wasiPkgs; };
  nawkWasm = import ./pkgs/nawk-wasm.nix { inherit lib pkgs wasiPkgs; };
  gnumakeWasm = import ./pkgs/gnumake-wasm.nix { inherit lib pkgs wasiPkgs; };

  clangLldWasi = import ./clang-lld-wasi.nix {
    inherit lib pkgs wasiStdenvClang23NoLibcxx llvm23MonorepoSrc;
    inherit (sysroot) libcxx23Wasi;
  };

  llvmWasi = import ./llvm-wasi.nix {
    inherit lib pkgs wasiStdenvClang23NoLibcxx llvm23MonorepoSrc;
    inherit (sysroot) libcxx23Wasi;
  };

  wamrcWasm = import ./wamrc-wasm.nix {
    inherit lib pkgs wasiPkgs wasiStdenvClang23NoLibcxx llvmWasi wamr;
    inherit (sysroot) libcxx23Wasi;
  };

  mkWasiSystem = import ./pack.nix { inherit lib pkgs wasiPkgs; };

  extractIntDefine =
    macro: file:
    let
      lines = lib.splitString "\n" (builtins.readFile file);
      rx = "^[[:space:]]*#[[:space:]]*define[[:space:]]+${macro}[[:space:]]+([0-9]+).*";
      matches = builtins.filter (x: x != null) (map (builtins.match rx) lines);
    in
    if matches == [ ] then throw "Missing #define ${macro} in ${toString file}" else builtins.head (builtins.head matches);

  wamrVer = lib.concatStringsSep "." (
    map (m: extractIntDefine m "${wamr}/core/version.h") [ "WAMR_VERSION_MAJOR" "WAMR_VERSION_MINOR" "WAMR_VERSION_PATCH" ]
  );
  aotVer = extractIntDefine "AOT_CURRENT_VERSION" "${wamr}/core/config.h";
  llvmVer = clangLldWasi.version;
  wasiLibcVer = wasiPkgs.wasilibc.version;

  toolchain = [
    { id = "clang-lld"; name = "Clang / LLD"; version = llvmVer; qualifiers = [ ]; }
    { id = "wasi-libc"; name = "wasi-libc"; version = wasiLibcVer; qualifiers = [ ]; }
    { id = "wamrc"; name = "WAMR"; version = wamrVer; qualifiers = [ "AOT v${aotVer}" "LLVM ${llvmWasi.version}" ]; }
    { id = "make"; name = "GNU Make"; version = gnumakeWasm.version; qualifiers = [ ]; }
    { id = "toybox"; name = "Toybox"; version = toyboxWasm.version; qualifiers = [ ]; }
    { id = "awk"; name = "One True Awk"; version = nawkWasm.version; qualifiers = [ ]; }
  ];

  doc = label: url: { inherit label url; };
  licenseGroups = [
    [
      {
        id = "llvm"; label = "LLVM"; title = "LLVM ${llvmVer} — License & Notices";
        docs = [
          (doc "LLVM LICENSE.TXT" "license/llvm/LICENSE.TXT")
          (doc "LLVMSupport Regex Notice" "license/llvm/NOTICE-regex.txt")
          (doc "LLVMSupport BLAKE3 License" "license/llvm/BLAKE3-LICENSE.txt")
        ];
      }
      { id = "clang"; label = "Clang"; title = "Clang ${llvmVer} — License"; docs = [ (doc "Clang LICENSE.TXT" "license/clang/LICENSE.TXT") ]; }
      { id = "lld"; label = "LLD"; title = "LLD (wasm-ld) ${llvmVer} — License"; docs = [ (doc "LLD LICENSE.TXT" "license/lld/LICENSE.TXT") ]; }
    ]
    [
      {
        id = "wamr"; label = "WAMR"; title = "WebAssembly Micro Runtime (WAMR) ${wamrVer} — License";
        docs = [ (doc "WAMR LICENSE" "license/wamr/LICENSE.txt") ];
      }
    ]
    [
      {
        id = "wasi-libc"; label = "wasi-libc & WASI Runtime";
        title = "wasi-libc ${wasiLibcVer} & WASI Runtime Libraries — Licenses & Notices";
        docs = [
          (doc "wasi-libc Overview" "license/wasi-libc/wasi-libc-LICENSE.txt")
          (doc "wasi-libc (Apache-2.0 / LLVM)" "license/wasi-libc/wasi-libc-LICENSE-APACHE-LLVM.txt")
          (doc "wasi-libc (Apache-2.0)" "license/wasi-libc/wasi-libc-LICENSE-APACHE.txt")
          (doc "wasi-libc (MIT)" "license/wasi-libc/wasi-libc-LICENSE-MIT.txt")
          (doc "musl COPYRIGHT" "license/wasi-libc/musl-COPYRIGHT.txt")
          (doc "cloudlibc LICENSE" "license/wasi-libc/cloudlibc-LICENSE.txt")
          (doc "musl-fts COPYING" "license/wasi-libc/musl-fts-COPYING.txt")
          (doc "musl-fts NOTICE" "license/wasi-libc/musl-fts-NOTICE.md")
          (doc "dlmalloc / emmalloc NOTICE" "license/wasi-libc/dlmalloc-emmalloc-NOTICE.txt")
          (doc "compiler-rt LICENSE.TXT" "license/wasi-libc/compiler-rt-LICENSE.TXT")
          (doc "libc++ LICENSE.TXT" "license/wasi-libc/libcxx-LICENSE.TXT")
          (doc "libc++abi LICENSE.TXT" "license/wasi-libc/libcxxabi-LICENSE.TXT")
          (doc "libunwind LICENSE.TXT" "license/wasi-libc/libunwind-LICENSE.TXT")
        ];
      }
    ]
    [
      { id = "gnumake"; label = "GNU Make"; title = "GNU Make ${gnumakeWasm.version} — License"; docs = [ (doc "GNU Make COPYING" "license/gnumake/COPYING") ]; }
      { id = "toybox"; label = "Toybox"; title = "Toybox ${toyboxWasm.version} — License"; docs = [ (doc "Toybox LICENSE" "license/toybox/LICENSE") ]; }
      { id = "nawk"; label = "One True Awk"; title = "One True Awk (${nawkWasm.version}) — License"; docs = [ (doc "One True Awk LICENSE" "license/nawk/LICENSE") ]; }
    ]
  ];

  licenseBundle = pkgs.runCommand "wasi-system-licenses" { } ''
    set -euo pipefail
    mkdir -p "$out"/{llvm,clang,lld,wamr,wasi-libc,gnumake,nawk,toybox}
    cp "${clangLldWasi.src}/llvm/LICENSE.TXT" "$out/llvm/LICENSE.TXT"
    cp "${clangLldWasi.src}/llvm/lib/Support/COPYRIGHT.regex" "$out/llvm/NOTICE-regex.txt"
    cp "${clangLldWasi.src}/llvm/lib/Support/BLAKE3/LICENSE" "$out/llvm/BLAKE3-LICENSE.txt"
    cp "${clangLldWasi.src}/clang/LICENSE.TXT" "$out/clang/LICENSE.TXT"
    cp "${clangLldWasi.src}/lld/LICENSE.TXT" "$out/lld/LICENSE.TXT"
    for p in compiler-rt libcxx libcxxabi libunwind; do
      cp "${llvm23MonorepoSrc}/$p/LICENSE.TXT" "$out/wasi-libc/$p-LICENSE.TXT"
    done
    cp "${wamrcWasm.src}/LICENSE" "$out/wamr/LICENSE.txt"

    ws="${wasiPkgs.wasilibc.src}"
    cp "$ws/LICENSE" "$out/wasi-libc/wasi-libc-LICENSE.txt"
    cp "$ws/LICENSE-APACHE-LLVM" "$out/wasi-libc/wasi-libc-LICENSE-APACHE-LLVM.txt"
    cp "$ws/LICENSE-APACHE" "$out/wasi-libc/wasi-libc-LICENSE-APACHE.txt"
    cp "$ws/LICENSE-MIT" "$out/wasi-libc/wasi-libc-LICENSE-MIT.txt"
    cp "$ws/libc-top-half/musl/COPYRIGHT" "$out/wasi-libc/musl-COPYRIGHT.txt"
    cp "$ws/libc-bottom-half/cloudlibc/LICENSE" "$out/wasi-libc/cloudlibc-LICENSE.txt"
    cp "$ws/fts/musl-fts/COPYING" "$out/wasi-libc/musl-fts-COPYING.txt"
    cp "$ws/fts/musl-fts/NOTICE.wasi-libc.md" "$out/wasi-libc/musl-fts-NOTICE.md"
    {
      echo "=== wasi-libc/dlmalloc/src/malloc.c ==="
      awk '/^\/\*/{p=1} p{print} /\*\//{if(p)exit}' "$ws/dlmalloc/src/malloc.c"
      echo ""
      echo "=== wasi-libc/emmalloc/emmalloc.c ==="
      awk '/^\/\*/{p=1} p{print} /\*\//{if(p)exit}' "$ws/emmalloc/emmalloc.c"
    } > "$out/wasi-libc/dlmalloc-emmalloc-NOTICE.txt"

    tar -xzOf "${gnumakeWasm.src}" --wildcards '*/COPYING' > "$out/gnumake/COPYING"
    cp "${nawkWasm.src}/LICENSE" "$out/nawk/LICENSE"
    cp "${toyboxWasm.src}/LICENSE" "$out/toybox/LICENSE"
  '';

  wasiRuntimeSrc = lib.fileset.toSource { root = ../.; fileset = ../wasi.js; };

  baseWasiModule = {
    name = lib.mkDefault "wasi-system";
    version = lib.mkDefault "0.2.0";
    systemPackages = [ sysroot.wasiSysroot23 ];
    storeSpecs = {
      llvm = { package = clangLldWasi; binPath = "bin/llvm"; preload = true; };
      make = { package = gnumakeWasm; binPath = "bin/make"; preload = true; };
      toybox = { package = toyboxWasm; binPath = "bin/toybox"; preload = true; };
      awk = { package = nawkWasm; binPath = "bin/awk"; preload = true; };
      wamrc = { package = wamrcWasm; binPath = "bin/wamrc"; preload = false; };
    };
    environment = {
      WASI_SDK = "/run/current-system/sw";
      WAMRC = "/run/current-system/sw/bin/wamrc";
    };
    staticFiles."wasi.js" = "${wasiRuntimeSrc}/wasi.js";
    inherit toolchain licenseGroups licenseBundle;
    prefetch.sysroot = sysroot.wasiSysroot23;
  };

  wasiSystem = mkWasiSystem [ baseWasiModule { sidecars = precompress; } ];
  wasiSystemPrecompressed = mkWasiSystem [ baseWasiModule { sidecars = [ "br" "gz" ]; } ];

  devShell = pkgs.mkShell {
    packages = [ pkgs.binaryen pkgs.brotli pkgs.cmake pkgs.jq pkgs.ninja pkgs.nodejs_22 ];
  };

  frontendSrc = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [ ../index.html ../worker.js ];
  };

  guestSrc = lib.fileset.toSource {
    root = ../../.;
    fileset = lib.fileset.unions [
      ../../guest/Makefile
      ../../guest/fauxmod_guest_shim.c
      ../../guest/fauxmod_guest_driver.cpp
      ../../guest/fauxmod_guest_wire.cpp
      ../../include/fauxmod_wire.h
      ../../include/fauxmod_wire_sig.hpp
      ../../include/fauxmod_wire_ops.def
    ];
  };
  guestPkg = pkgs.runCommand "fauxmod-guest-src" { } ''cp -r "${guestSrc}" "$out"'';
  cxxFlags = ver: [ "-std=c++20" "-fno-exceptions" "-fno-rtti" "-DFAUXMOD_GUEST_SDK${ver}=1" ];

  tailorModule = {
    name = "fauxmod-tailor";
    storePaths = [ guestPkg ];
    staticFiles = {
      "index.html" = "${frontendSrc}/index.html";
      "worker.js" = "${frontendSrc}/worker.js";
    };
    extraMetadata.guestDir = "/nix/store/${builtins.unsafeDiscardStringContext (baseNameOf (toString guestPkg))}/guest";
    prefetch = {
      triples = [
        { triple = "wasm32-wasi"; flags = [ ]; }
        { triple = "wasm32-wasip1-threads"; flags = [ "-pthread" "-DFAUXMOD_GUEST_THREADS=1" ]; }
      ];
      mockHeaders = [ "fmod.h" "fmod_output.h" "fmod_studio.h" ];
      storePaths = [ guestPkg ];
      sources = [
        { file = "${guestPkg}/guest/fauxmod_guest_shim.c"; lang = "c"; flags = [ "-std=c23" "-DFAUXMOD_GUEST_SDK204=1" ]; }
        { file = "${guestPkg}/guest/fauxmod_guest_driver.cpp"; lang = "c++"; flags = cxxFlags "204"; }
      ] ++ map (v: { file = "${guestPkg}/guest/fauxmod_guest_wire.cpp"; lang = "c++"; flags = cxxFlags v; }) [ "110" "202" "203" "204" ];
    };
  };

  tailor = mkWasiSystem [ baseWasiModule tailorModule { sidecars = precompress; } ];
  tailorPrecompressed = mkWasiSystem [ baseWasiModule tailorModule { sidecars = [ "br" "gz" ]; } ];
in
{
  default = tailor;
  flakeOutputs = {
    packages = {
      default = tailor;
      inherit tailor;
      tailor-precompressed = tailorPrecompressed;
      wasi-system = wasiSystem;
      wasi-system-precompressed = wasiSystemPrecompressed;
    };
    devShells = { default = devShell; tailor = devShell; wasi = devShell; };
  };
  inherit
    mkWasiSystem baseWasiModule wasiSystem wasiSystemPrecompressed
    tailorModule tailor tailorPrecompressed devShell
    toyboxWasm nawkWasm gnumakeWasm clangLldWasi llvmWasi wamrcWasm
    ;
  inherit (sysroot)
    compilerRt23Wasi compilerRt23Threads wasilibcThreads
    libcxx23Wasi libcxx23Threads wasiSysroot23
    ;
}
