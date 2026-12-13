{
  description = "fauxmod";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
  };

  outputs =
    { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" ];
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
      packages = forEachSystem ({ pkgs, ... }: (import ./tailor/nix { inherit pkgs; }).flakeOutputs.packages);
      devShells = forEachSystem ({ pkgs, ... }: (import ./tailor/nix { inherit pkgs; }).flakeOutputs.devShells);
    };
}
