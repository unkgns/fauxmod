# SPDX-License-Identifier: MIT
{
  lib,
  stdenv,
  cmake,
  ninja,
  pkg-config,
  sdl3,
  simde,
  wamr,
  fmodSdk,
  version ? "0.1.0",
  libName ? "fauxmod",
  withSdl ? stdenv.hostPlatform.isLinux,
  enableThreads ? true,
  enableSimd ? true,
  guestModule ? null,
  testBanks ? null,
  doCheck ? true,
}:

let
  fauxmodSrc = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../CMakeLists.txt
      ../LICENSE
      ../include
      ../src
      ../test
    ];
  };
in
stdenv.mkDerivation {
  pname = libName;
  inherit version;
  src = fauxmodSrc;

  postUnpack = ''
    mkdir -p "$sourceRoot/third_party"
    cp -r "${wamr}" "$sourceRoot/third_party/wamr"
    chmod -R u+w "$sourceRoot/third_party/wamr"
  '';

  nativeBuildInputs = [
    cmake
    ninja
  ] ++ lib.optionals withSdl [
    pkg-config
  ];

  buildInputs = lib.optionals withSdl [
    sdl3
  ];

  cmakeFlags =
    [
      "-DFAUXMOD_LIB_NAME=${libName}"
      "-DFAUXMOD_FMOD_SDK=${fmodSdk}"
      (lib.cmakeBool "FAUXMOD_SDL" withSdl)
      (lib.cmakeBool "FAUXMOD_WAMR_THREADS" enableThreads)
      (lib.cmakeBool "FAUXMOD_WAMR_SIMD" enableSimd)
      (lib.cmakeBool "FAUXMOD_BUILD_TESTS" doCheck)
    ]
    ++ lib.optional enableSimd "-DFETCHCONTENT_SOURCE_DIR_SIMDE=${simde.src}"
    ++ lib.optional (guestModule != null) "-DFAUXMOD_TEST_MODULE=${guestModule}"
    ++ lib.optional (testBanks != null) "-DFAUXMOD_TEST_BANKS=${testBanks}";

  inherit doCheck;

  preCheck = ''
    export SDL_AUDIODRIVER=dummy
  '';

  meta = {
    description = "FMOD Core and Studio C/C++ ABI shim over embedded WAMR";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
  };
}
