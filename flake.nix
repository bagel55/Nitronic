{
  description = "Nitronic: a desktop built from a GNOME fork";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs = { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      system = "x86_64-linux";

      # Components: source in ./<name>, recipe in nix/pkgs/<name>.
      # Values are the nixpkgs names the recipes (started from nixpkgs 26.11) still
      # use for each other internally.
      components = {
        compositor = "mutter";
        shell = "gnome-shell";
        greeter = "gdm";
        session = "gnome-session";
        daemon = "gnome-settings-daemon";
        settings = "gnome-control-center";
        portal = "xdg-desktop-portal-gnome";
        session-ctl = "gnome-session-ctl";
        settings-backend = null; # new in Nitronic, no nixpkgs name
      };

      nitronicFor = pkgs: lib.makeScope pkgs.newScope (self:
        lib.mapAttrs' (name: _:
          lib.nameValuePair "nitronic-${name}" (self.callPackage ./nix/pkgs/${name}/package.nix { }))
          components
        # recipes ask for each other by these names
        // lib.mapAttrs' (name: upstream: lib.nameValuePair upstream self."nitronic-${name}")
          (lib.filterAttrs (_: upstream: upstream != null) components));

      pkgs = nixpkgs.legacyPackages.${system};
      nitronic = nitronicFor pkgs;
      packageNames = map (name: "nitronic-${name}") (lib.attrNames components);
    in
    {
      # Nitronic's packages as built from its own pinned nixpkgs (flake.lock), the same
      # builds CI puts in the binary cache. Set `inputs.nitronic.inputs.nixpkgs.follows`
      # to build them against your own nixpkgs instead (no cache, compiled locally).
      overlays.default = final: prev: lib.getAttrs packageNames self.packages.${system};

      packages.${system} = lib.getAttrs packageNames nitronic;

      checks.${system}.headless-boot = nitronic.callPackage ./nix/tests/headless-boot.nix { };

      nixosModules.default = import ./nix/nixos { overlay = self.overlays.default; };
    };
}
