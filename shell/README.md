# Nitronic Shell

`nitronic-shell` is the Nitronic desktop's user interface: the top bar, overview,
app grid, dash, notifications, quick settings, OSDs, and the lock and login
screens. It is C, started from GNOME Shell (whose JavaScript it replaces), and
runs inside Nitronic's compositor (`../compositor`) as one process that is also
the display server. Part of [Nitronic](https://github.com/bagel55/nitronic);
the repository's [README](../README.md) covers the other components.

## Layout

- `src/`: the shell (`main.c` parses options, `shell-main.c` builds the parts),
  `src/st/` its toolkit, `src/dbus-services/` the helper processes.
- `data/`: theme (SCSS), GSettings schema, D-Bus interface descriptions; the
  session modes are built in (`src/shell-session-mode.c`).
- `tests/`: unit tests (`unit-c/`), automation modules the shell loads with
  `--automation-module` (`shell/`, listed in `shell/automation-modules`), and the
  conventions check.
- [`PARITY.md`](PARITY.md): every feature against GNOME's, with how each is tested.

## Building and running

From the repository root:

```sh
nix build .#nitronic-shell     # the package the desktop runs
nix run .#devkit               # the shell from this checkout, in a window
nix build .#checks.x86_64-linux.headless-boot   # boot it headless, as CI does
nix build .#checks.x86_64-linux.unit-tests      # the unit suite
nix build .#checks.x86_64-linux.automation      # every automation module, headless
nix build .#checks.x86_64-linux.conventions     # the code conventions, no build
```

`nix develop` gives the build dependencies for a meson/ninja loop
(`meson setup <dir> shell`).

## Documentation

- [Coding style](docs/c-coding-style.md) and [debugging](docs/debugging.md)
- `man nitronic-shell` for the command-line options

## License

GPL-2.0-or-later; see [COPYING](COPYING).
