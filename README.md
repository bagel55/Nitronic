# Nitronic

A desktop built from a fork of GNOME's desktop components, packaged with Nix.

Status: freshly imported. Every component is still identical to the GNOME 51 release
it came from; Nitronic-specific changes and the rename come next. See [ROADMAP.md](ROADMAP.md).

## Layout

| Folder | From | What it is |
|---|---|---|
| `mutter/` | GNOME/mutter | compositor and window manager |
| `gnome-shell/` | GNOME/gnome-shell | panel, overview, app grid, notifications, lock and login screen UI |
| `gdm/` | GNOME/gdm | display manager (its UI is gnome-shell in login mode) |
| `gnome-session/` | GNOME/gnome-session | session startup |
| `gnome-settings-daemon/` | GNOME/gnome-settings-daemon | background services: power, media keys, color, ... |
| `gnome-control-center/` | GNOME/gnome-control-center | settings app |
| `gsettings-desktop-schemas/` | GNOME/gsettings-desktop-schemas | settings definitions |
| `xdg-desktop-portal-gnome/` | GNOME/xdg-desktop-portal-gnome | screen sharing, file pickers |

`upstream.json` records which upstream release each folder is based on.

GTK, GLib and libadwaita are used as plain dependencies from nixpkgs.

## Nix

The flake reuses nixpkgs' build recipes and only swaps in these folders as source.

- `overlays.default`: replaces the nixpkgs packages above with Nitronic's
- `packages.x86_64-linux.<component>`: build a single component
- `checks.x86_64-linux.<component>`: folder still matches its upstream release
  (remove a component from this once it carries Nitronic changes)
- `nixosModules.default`: `services.desktopManager.nitronic.enable = true;`

Using it from a NixOS flake:

```nix
inputs.nitronic.url = "github:bagel55/nitronic";
inputs.nitronic.inputs.nixpkgs.follows = "nixpkgs";
# modules = [ nitronic.nixosModules.default ... ];
```

## Pulling upstream releases

```sh
scripts/upstream-update <component> <version>   # e.g. scripts/upstream-update mutter 51.2
```

Applies the upstream diff between the recorded release and the new one with a 3-way
merge, so upstream fixes land on top of Nitronic changes. Security fixes for mutter,
gnome-shell (lock screen) and gdm should always be pulled.

## License

Each component keeps its upstream license (GPL-2.0-or-later for most; see the
`COPYING` file in each folder).
