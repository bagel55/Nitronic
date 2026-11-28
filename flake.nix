{
  description = "Nitronic: a desktop built from a GNOME fork";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs = { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      system = "x86_64-linux";

      # Each component lives in its own folder and replaces the nixpkgs package of
      # the same name. Build recipes (dependencies, patches, flags) stay nixpkgs'.
      components = [
        "mutter"
        "gnome-shell"
        "gdm"
        "gnome-session"
        "gnome-settings-daemon"
        "gnome-control-center"
        "gsettings-desktop-schemas"
        "xdg-desktop-portal-gnome"
      ];

      # gsettings-desktop-schemas is built but not swapped into the system: nearly
      # every GTK app depends on it, so replacing it rebuilds all of GTK. Nitronic's
      # own settings should go in a separate schema package instead.
      systemWide = lib.remove "gsettings-desktop-schemas" components;

      withOurSrc = pkgs: name: pkgs.${name}.overrideAttrs { src = ./. + "/${name}"; };

      overlay = final: prev: lib.genAttrs systemWide (withOurSrc prev);

      stock = nixpkgs.legacyPackages.${system};
      pkgs = stock.extend overlay;
    in
    {
      overlays.default = overlay;

      packages.${system} = lib.genAttrs components (name:
        if lib.elem name systemWide then pkgs.${name} else withOurSrc stock name);

      # `nix flake check`: every folder still matches the upstream release it was
      # imported from. Expected to fail once a component has Nitronic changes;
      # drop that component from the list then.
      checks.${system} = lib.genAttrs components (name:
        stock.runCommand "${name}-matches-upstream" { } ''
          mkdir upstream
          tar -xf ${stock.${name}.src} -C upstream --strip-components=1
          diff -r --no-dereference upstream ${./. + "/${name}"}
          touch $out
        '');

      nixosModules.default = { config, lib, ... }: {
        options.services.desktopManager.nitronic.enable =
          lib.mkEnableOption "the Nitronic desktop";

        config = lib.mkIf config.services.desktopManager.nitronic.enable {
          nixpkgs.overlays = [ overlay ];
          services.desktopManager.gnome.enable = true;
          services.displayManager.gdm.enable = true;
        };
      };
    };
}
