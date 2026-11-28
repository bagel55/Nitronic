# Nitronic roadmap

The goal: a desktop that doesn't have stupid problems. One place to configure it, one
place its configuration lives, and an app menu the user organizes, not the distro.

## Phase 0: groundwork

- [x] Import GNOME 51 components, build them from this repo with nixpkgs' recipes
- [x] `scripts/upstream-update` for pulling upstream fixes with a 3-way merge
- [ ] Run it as the daily desktop (`services.desktopManager.nitronic.enable` in bagel55/nixos)
- [ ] Development loop: run a patched gnome-shell nested (`gnome-shell --devkit`) without logging out
- [ ] Binary cache for Nitronic builds, so machines don't each compile mutter/gnome-shell
- [ ] Rename: session name in the login menu, branding, user-visible strings.
      Internal D-Bus names and GSettings IDs stay GNOME-compatible until there's a reason to
      break them; third-party apps and extensions talk to those.

## Phase 1: one configuration app

**Nitronic Settings** replaces GNOME Settings, GNOME Tweaks, Alacarte (menu editor) and
GNOME Extensions with a single app, organized the way COSMIC Settings is: a short grouped
sidebar, each group opening into sub-pages instead of one long flat list.

Starting point is our `gnome-control-center` fork (GTK4/libadwaita, C): keep its panels, replace
its navigation, and pull the other apps' functionality in as panels.

Proposed structure:

| Group | Contains | Comes from |
|---|---|---|
| Network & wireless | Wi-Fi, wired, VPN, proxy | Settings |
| Bluetooth | | Settings |
| Accessibility | | Settings |
| Desktop | Appearance, fonts, wallpaper, panel, overview, workspaces, window behaviour, extensions | Settings, Tweaks, Extensions |
| Displays | | Settings |
| Sound | | Settings |
| Power & battery | | Settings |
| Input devices | Keyboard, shortcuts, mouse, touchpad, tablet | Settings, Tweaks |
| Applications | App menu & folders, default apps, startup apps, permissions | Settings, Alacarte, Tweaks |
| Time & language | | Settings |
| System & accounts | Users, about, sharing, privacy | Settings |

- Tweaks' options become ordinary settings in the right group, not a separate "advanced" app.
- Extensions: install, list, toggle, update and open each extension's preferences inside
  Settings (Nitronic extensions, see phase 4).
- Menu editing is part of Applications (see phase 3).

## Phase 2: one configuration folder

Everything Nitronic stores about a user lives in `~/.config/nitronic/`, as human-readable files.
Switching to or away from Nitronic, backing it up or syncing it means copying one folder, and a
home-manager module only has to write files there.

Today that state is spread over the binary dconf database (`~/.config/dconf/user`),
`~/.config/monitors.xml`, `~/.local/share/gnome-shell/`, `~/.config/gnome-session/`, keyring
and per-app files.

- GSettings supports pluggable backends, and GLib ships a keyfile backend. Nitronic's own components
  read and write their schemas through it into `~/.config/nitronic/*.ini`; third-party apps keep
  using dconf for their own settings.
- Move the rest (monitor layout, extensions and their settings, app folders, startup apps) under the
  same folder.
- Define and document the layout and version it, so changes can be migrated.
- First run: import an existing GNOME setup; provide an export back to plain GNOME.
- **home-manager module** (`programs.nitronic`) generated from the schemas, writing the same files.

## Phase 3: user-owned app organization

No distro-imposed categories. No Education / Games / Graphics / Internet / Office folders, from
`.desktop` Categories or from GNOME's default app folders. The only folders that exist are the ones
the user creates, plus one:

- **Nitronic**: Nitronic's own apps (Settings, Files, ...), so someone switching over sees one new
  folder instead of a pile of unfamiliar apps. The user can rename, empty or delete it.

Everything else is a flat, alphabetical list until the user organizes it.

- The app grid's folders, the menu shown to any XDG menu reader (a minimal `applications.menu`)
  and Settings → Applications all use the same folder definitions, stored in
  `~/.config/nitronic/` (phase 2).
- Settings → Applications does what Alacarte did: create/rename folders, move apps, hide apps,
  rename apps and change icons. Renames and hides are written as standard `.desktop` overrides
  so other software respects them.
- Newly installed apps land at the top level, never auto-sorted into a folder.

## Phase 4: Nitronic extensions

Nitronic has its own extension system instead of GNOME Shell's. No extensions website, no
review queue, no zip downloads: **an extension is a git repo, and installing it means pasting
the repo link** into Settings → Desktop → Extensions.

- Each extension repo carries a manifest at its root (name, description, entry point, which
  Nitronic versions it supports, settings schema).
- Installing records the repo URL and the exact commit in `~/.config/nitronic/` (phase 2); the code
  is fetched from that and can always be re-fetched. Updating moves the pinned commit forward,
  showing what changed; rolling back moves it back.
- Extensions run inside the shell with full access, so installing shows the repo and commit being
  trusted, and updates are never silent.
- An extension's settings live with the rest of Nitronic's config and appear on its page in Settings.
- home-manager: `programs.nitronic.extensions = [ "github:owner/repo" ];`, pinned like any flake input.
- A Nitronic extension API designed for this, replacing GNOME Shell's monkey-patching model.
  GNOME Shell extensions are not supported.

## Open questions

- When does a component's build diverge enough to need its own derivation instead of nixpkgs'?
- Which COSMIC ideas beyond Settings layout are worth taking (panel applets, tiling)?
