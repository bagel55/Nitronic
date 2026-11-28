# Nitronic

A desktop built from a fork of GNOME's desktop components, packaged with Nix.

Status: renaming in progress. Pass 1 (own packages and NixOS module, Nitronic session,
renamed shell/compositor executables) is done. See [ROADMAP.md](ROADMAP.md).

## Layout

| Folder | From | What it is |
|---|---|---|
| `mutter/` | GNOME/mutter | compositor and window manager |
| `gnome-shell/` | GNOME/gnome-shell | panel, overview, app grid, notifications, lock and login screen UI |
| `gdm/` | GNOME/gdm | display manager (its UI is gnome-shell in login mode) |
| `gnome-session/` | GNOME/gnome-session | session startup |
| `gnome-settings-daemon/` | GNOME/gnome-settings-daemon | background services: power, media keys, color, ... |
| `gnome-control-center/` | GNOME/gnome-control-center | settings app |
| `xdg-desktop-portal-gnome/` | GNOME/xdg-desktop-portal-gnome | screen sharing, file pickers |

GTK, GLib and libadwaita are used as plain dependencies from nixpkgs.

## Nix

Packages: `nitronic-compositor`, `-shell`, `-greeter`, `-session`, `-daemon`, `-settings`, `-portal`
(recipes in `nix/pkgs/`, started from nixpkgs 26.11's).

- `overlays.default`: adds the `nitronic-*` packages; nothing in nixpkgs is replaced
- `packages.x86_64-linux.nitronic-<name>`: build a single component
- `nixosModules.default`: `services.desktopManager.nitronic.enable = true;` (desktop) and
  `services.displayManager.nitronic-greeter` (login screen, on by default), in `nix/nixos/`

Using it from a NixOS flake:

```nix
inputs.nitronic.url = "github:bagel55/nitronic";
inputs.nitronic.inputs.nixpkgs.follows = "nixpkgs";
# modules = [ nitronic.nixosModules.default ... ];
```

## License

Each component keeps its upstream license (GPL-2.0-or-later for most; see the
`COPYING` file in each folder).
