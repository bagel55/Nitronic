{
  description = "Nitronic: a desktop built from a GNOME fork";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs = { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      system = "x86_64-linux";

      # Nitronic package name -> upstream component folder. Recipes live in
      # nix/pkgs/<name>, started from nixpkgs 26.11's.
      components = {
        compositor = "mutter";
        shell = "gnome-shell";
        greeter = "gdm";
        session = "gnome-session";
        daemon = "gnome-settings-daemon";
        settings = "gnome-control-center";
        portal = "xdg-desktop-portal-gnome";
      };

      # Components still identical to their upstream release (see checks).
      unmodified = [ "gsettings-desktop-schemas" ];

      nitronicFor = pkgs: lib.makeScope pkgs.newScope (self:
        lib.mapAttrs' (name: _:
          lib.nameValuePair "nitronic-${name}" (self.callPackage ./nix/pkgs/${name}/package.nix { }))
          components
        # the recipes still ask for each other by their upstream names
        // lib.mapAttrs' (name: upstream: lib.nameValuePair upstream self."nitronic-${name}") components);

      pkgs = nixpkgs.legacyPackages.${system};
      nitronic = nitronicFor pkgs;
      packageNames = map (name: "nitronic-${name}") (lib.attrNames components);
    in
    {
      overlays.default = final: prev: lib.getAttrs packageNames (nitronicFor prev);

      packages.${system} = lib.getAttrs packageNames nitronic;

      # Folders that should still match the upstream release they were imported from.
      checks.${system} = lib.genAttrs unmodified (folder:
        pkgs.runCommand "${folder}-matches-upstream" { } ''
          mkdir upstream
          tar -xf ${pkgs.${folder}.src} -C upstream --strip-components=1
          diff -r --no-dereference upstream ${./. + "/${folder}"}
          touch $out
        '');

      nixosModules.default = import ./nix/nixos { overlay = self.overlays.default; };
    };
}
