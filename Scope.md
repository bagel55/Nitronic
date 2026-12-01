# Scope

What Nitronic is and what stays out: the owner's lines, and with `CLAUDE.md`'s Hazards the only binding ones. Where each part stands is in `ROADMAP.md`.

## The floor

- GNOME is the floor: no change may leave Nitronic doing less or worse than GNOME 51 does (features, supported hardware and software, robustness). Removing something needs a replacement at least as good. Extensions are the one deliberate exception.
- Dropped on purpose, each with its replacement: X11 sessions (X apps run through Xwayland), remote display and XDMCP login, the extension system (features built in), the shell's JavaScript and GJS, with Looking Glass and `Eval` (the shell is C; C debugging instead) and GNOME Software hooks.

## What it's made of

- Each piece is written in whatever language suits it best. The shell is C because C was best for it; nothing is rewritten only to change its language.
- No extension system. Tiling, panel autohide, a tray for app indicators and optional blur are built in.
- Everything Nitronic offers is built into Nitronic, not left to outside tools the user has to find and install: compatibility, features and quality of life alike. Where a good outside project exists, it's brought into the repo as Nitronic's own piece. Built in never means always running: a feature costs nothing until it's used (a live wallpaper's renderer only runs while one is set).
- GTK, GLib and libadwaita come from nixpkgs as plain dependencies, never forked.
- Nitronic doesn't track upstream GNOME: rename and change freely, no need to keep diffs mergeable.

## Names

- Every GNOME reference is renamed to Nitronic (IDs prefixed `io.github.bagel55.Nitronic`), except names outside software calls (`org.gnome.desktop.*` schemas GTK reads, `org.gnome.SessionManager`, ...): those keep answering as compatibility aliases, listed in `COMPAT.md` and `nix/nixos/compat.nix`.
- C type and function prefixes (Meta, Shell, St, Clutter, ...) are not renamed.
- `XDG_CURRENT_DESKTOP=Nitronic`; software that knows GNOME but not Nitronic keeps its GNOME behaviour.

## The look

- Nitronic's logo and every icon it makes (its own apps, Settings pages, the shell's own symbols where they're drawn in colour) share one look that fits the name: brushed steel with a light chrome gradient.
- The feel stays soft and homely like GNOME's, but a little less rounded: tighter corners, firmer shapes.
- One uniform set: the same grid, light source, finish and weight across every icon, and each one says plainly what its app does.

## Where it runs

- Any systemd-based Linux distro, x86_64, Wayland. Nothing outside the Nix integration assumes NixOS. It builds with plain meson from distro libraries, and it installs from native packages for the major distros or from Nix.
- Nix stays the source of truth: the recipes in `nix/pkgs/` (started from nixpkgs 26.11), the NixOS module in `nix/nixos/`, and a home-manager module. On Nix, Nitronic gives more: Settings writes changes into the user's Nix config, and Nix-only settings appear in it.
- It's the owner's daily desktop, through `bagel55/nixos`.

## The finished desktop

- Five processes on one shared library (`libnitronic`): shell (compositor, panel, launcher, notifications, lock screen), daemon, session, greeter (Wayland only, local seats), portal.
- One settings app editing `~/.config/nitronic`, where all of Nitronic's own configuration lives as text.
- A layout built from general parts (panels, interchangeable widgets, overview views) that can recreate GNOME, KDE Plasma, COSMIC, Windows, macOS, Hyprland and other desktops' UI, with presets for each, with GNOME's as the default.
- Its own suite of GTK4 and libadwaita apps.
