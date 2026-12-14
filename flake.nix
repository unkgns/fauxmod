{
  description = "fauxmod";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
    wamr = {
      url = "github:unkgns/wamr/gns/fauxmod-2.4.x";
      flake = false;
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      wamr,
    }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "aarch64-darwin"
      ];
      wamrSrc =
        if builtins.pathExists (self + "/third_party/wamr/CMakeLists.txt") then
          builtins.path {
            path = self + "/third_party/wamr";
            name = "wamr-src";
          }
        else
          wamr;
      forEachSystem =
        f:
        nixpkgs.lib.genAttrs systems (
          system:
          f {
            inherit system;
            pkgs = import nixpkgs { inherit system; };
          }
        );
    in
    {
      lib = forEachSystem (
        { pkgs, ... }: (import ./nix { inherit pkgs; wamr = wamrSrc; }).flakeOutputs.lib
      );
      overlays.default =
        final: prev:
        let
          nx = import ./nix {
            pkgs = final;
            wamr = wamrSrc;
          };
        in
        {
          inherit (nx) mkFauxmod;
          fauxmod-wamrc = nx.wamrc;
          fauxmod-wasi-sdk = nx.wasiSdk;
        };
      packages = forEachSystem (
        { pkgs, ... }: (import ./nix { inherit pkgs; wamr = wamrSrc; }).flakeOutputs.packages
      );
      devShells = forEachSystem (
        { pkgs, ... }: (import ./nix { inherit pkgs; wamr = wamrSrc; }).flakeOutputs.devShells
      );
    };
}
