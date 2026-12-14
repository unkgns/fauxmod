# SPDX-License-Identifier: MIT
{
  pkgs,
  wamr,
}:

let
  inherit (pkgs) lib;

  mkFauxmod =
    args:
    pkgs.callPackage ./fauxmod.nix (
      {
        inherit wamr;
      }
      // args
    );

  wasiSdk = import ./wasi-sdk.nix {
    inherit lib pkgs;
  };

  wamrc = import ./wamrc.nix {
    inherit lib pkgs wamr;
  };

  hostPackages = [
    pkgs.cmake
    pkgs.ninja
    pkgs.pkg-config
    pkgs.python3
  ];

  hostBuildInputs = lib.optionals pkgs.stdenv.hostPlatform.isLinux [
    pkgs.sdl3
  ];

  hostDevShell = pkgs.mkShell {
    packages = hostPackages;
    buildInputs = hostBuildInputs;
  };

  guestDevShell = pkgs.mkShellNoCC {
    packages = [
      pkgs.cmake
      pkgs.gnumake
      wamrc
    ];

    env = {
      WASI_SDK = "${wasiSdk}";
      WAMRC = "${wamrc}/bin/wamrc";
    };

    shellHook = ''
      unset NM
    '';
  };

  fullDevShell = pkgs.mkShell {
    packages = hostPackages ++ [
      pkgs.gnumake
      wamrc
    ];

    buildInputs = hostBuildInputs;

    env = {
      WASI_SDK = "${wasiSdk}";
      WAMRC = "${wamrc}/bin/wamrc";
    };

    shellHook = ''
      unset NM
    '';
  };
in
{
  inherit
    mkFauxmod
    wasiSdk
    wamrc
    hostDevShell
    guestDevShell
    fullDevShell
    ;

  flakeOutputs = {
    lib = {
      inherit mkFauxmod;
    };

    packages = {
      default = wamrc;
      inherit wamrc;
      wasi-sdk = wasiSdk;
    };

    devShells = {
      default = hostDevShell;
      guest = guestDevShell;
      full = fullDevShell;
    };
  };
}
