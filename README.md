# Nitronic

A desktop built from a fork of GNOME's desktop components, packaged with Nix.

Status: renaming in progress. Done: own packages and NixOS module, Nitronic session, all
executables, services, settings (now in `~/.config/nitronic`). Next: data folders, then restructuring into
five C processes on one shared library, the shell rewritten in C, and an own C app suite. See [ROADMAP.md](ROADMAP.md).

## Layout

| Folder | Started from | What it is | Main executable |
|---|---|---|---|
| `compositor/` | GNOME/mutter | compositor and window manager | `nitronic-compositor` |
| `shell/` | GNOME/gnome-shell | panel, overview, app grid, notifications, lock and login screen UI | `nitronic-shell` |
| `greeter/` | GNOME/gdm | display manager (its UI is the shell in login mode) | `nitronic-greeter` |
| `session/` | GNOME/gnome-session | session startup | `nitronic-session` |
| `session-ctl/` | nix-community/gnome-session-ctl | session control helper for systemd units | `nitronic-session-ctl` |
| `daemon/` | GNOME/gnome-settings-daemon | background services: power, media keys, color, ... (one process; smartcard, printers, mobile broadband separate) | `nitronic-daemon` |
| `settings/` | GNOME/gnome-control-center | settings app | `nitronic-settings` |
| `portal/` | GNOME/xdg-desktop-portal-gnome | screen sharing, file pickers | `xdg-desktop-portal-nitronic` |
| `settings-backend/` | new | stores Nitronic's settings as text in `~/.config/nitronic` | GIO module |
| `libnitronic/` | new | definitions shared by components (D-Bus interfaces) | data, `libnitronic.pc` |

GTK, GLib and libadwaita are used as plain dependencies from nixpkgs.

## Nix

Packages: `nitronic-compositor`, `-shell`, `-greeter`, `-session`, `-session-ctl`, `-daemon`, `-settings`, `-portal`,
`-settings-backend`, and `libnitronic`
(recipes in `nix/pkgs/`, started from nixpkgs 26.11's).

- `overlays.default`: adds the `nitronic-*` packages; nothing in nixpkgs is replaced
- `packages.x86_64-linux.nitronic-<name>`: build a single component
- `nixosModules.default`: `services.desktopManager.nitronic.enable = true;` (desktop) and
  `services.displayManager.nitronic-greeter` (login screen, on by default), in `nix/nixos/`

Using it from a NixOS flake:

```nix
inputs.nitronic.url = "github:bagel55/nitronic/stable";  # or no /stable for main
# modules = [ nitronic.nixosModules.default ... ];
```

Nitronic pins its own nixpkgs (`flake.lock`, moved to the newest nixos-26.11 weekly by CI), and
CI builds every package from it into the `nitronic` Cachix cache, so installs and updates download
instead of compiling. Adding `inputs.nitronic.inputs.nixpkgs.follows = "nixpkgs";` builds Nitronic
against your own nixpkgs instead: no extra copy of its dependencies, but no cache either.

`main` is where work lands; the `stable` tag moves to a commit only after it has run on real
hardware (the "Mark stable" Actions workflow moves it).

## Development

```sh
nix run .#devkit        # build the shell from this checkout and run it in a window
nix develop             # build dependencies of every component, for meson/ninja
nix build .#checks.x86_64-linux.headless-boot   # what CI runs: boot the shell headless
```

`devkit` runs inside your current session with its own session bus, so the real desktop is
untouched; close the window to stop it.

## License

Each component keeps its upstream license (GPL-2.0-or-later for most; see the
`COPYING` file in each folder).
