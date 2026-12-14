# SPDX-License-Identifier: MIT
{
  lib,
  pkgs,
  llvmPackages ? pkgs.llvmPackages,
  wamr,
}:

let
  extractIntDefine =
    macro: file:
    let
      lines = lib.splitString "\n" (builtins.readFile file);
      rx = "^[[:space:]]*#[[:space:]]*define[[:space:]]+${macro}[[:space:]]+([0-9]+).*";
      matches = builtins.filter (x: x != null) (map (builtins.match rx) lines);
    in
    if matches == [ ] then
      throw "Missing #define ${macro} in ${toString file}"
    else
      builtins.head (builtins.head matches);

  wamrVersion = lib.concatStringsSep "." (
    map (m: extractIntDefine m "${wamr}/core/version.h") [
      "WAMR_VERSION_MAJOR"
      "WAMR_VERSION_MINOR"
      "WAMR_VERSION_PATCH"
    ]
  );
in
pkgs.stdenv.mkDerivation {
  pname = "wamrc";
  version = wamrVersion;
  src = wamr;

  cmakeDir = "../wamr-compiler";

  nativeBuildInputs = [
    pkgs.cmake
    pkgs.ninja
  ];

  buildInputs = [
    llvmPackages.llvm.dev
    llvmPackages.llvm.lib
    pkgs.libffi
    pkgs.libxml2
    pkgs.ncurses
    pkgs.zlib
    pkgs.zstd
  ];

  hardeningDisable = [ "fortify" ];

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DWAMR_BUILD_WITH_CUSTOM_LLVM=1"
    "-DLLVM_DIR=${llvmPackages.llvm.dev}/lib/cmake/llvm"
  ];

  meta = {
    description = "WAMR ahead-of-time compiler (fauxmod fork, LLVM ${llvmPackages.llvm.version})";
    mainProgram = "wamrc";
    platforms = lib.platforms.unix;
  };
}
