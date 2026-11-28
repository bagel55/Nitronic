# Nitronic roadmap

The goal: a desktop that doesn't have stupid problems. One place to configure it, one
place its configuration lives, an app menu the user organizes, and its own suite of apps.
**Everything Nitronic ships is written in C.**

## The C rule

- Nitronic's desktop and apps are C (GTK4, libadwaita, GLib) and nothing else: no JavaScript,
  Python, Vala or Rust in anything that runs on the user's machine.
- Build tooling (meson, glib-mkenums, gdbus-codegen, ...) is fine; it never ships.
- Tests and maintainer scripts written in other languages get rewritten in C or deleted, one
  component at a time.
- No extensions. Features are built into Nitronic in C, not bolted on at runtime.

Where non-C code is today:

| Component | Non-C code | What happens |
|---|---|---|
| `shell/` | ~85,000 lines of JavaScript (`js/`): the whole UI | Rewritten in C (phase 2) |
| `shell/` | GJS, jasmine-gjs, JS tests | Removed once the UI is C |
| `compositor/` | Python test mocks, debug tools, keysym generators | Rewritten in C or deleted |
| `daemon/`, `settings/`, `portal/` | Python test mocks and scenario testers | Rewritten in C or deleted |
| `greeter/`, `session/`, `session-ctl/` | none | |

## Phase 0: groundwork

- [x] Import GNOME 51 components, build them from this repo
- [x] Run it as the daily desktop (`services.desktopManager.nitronic.enable` in bagel55/nixos)
- [x] Rename pass 1: own packages, NixOS module, Nitronic session
- [x] Rename pass 2: component folders and every executable (`nitronic-*`)
- [ ] Rename pass 3: systemd units, D-Bus services, settings IDs (`io.github.bagel55.Nitronic.*`),
      data folders, app IDs, branding. Names other software calls (`org.gnome.desktop.*` schemas
      GTK reads, `org.gnome.SessionManager`, `org.gnome.ScreenSaver`) keep answering as aliases.
- [ ] Rename pass 4: `XDG_CURRENT_DESKTOP=Nitronic` without `:GNOME`. First force
      `--password-store=gnome-libsecret` for Brave, VS Code and Vesktop (otherwise they lose saved
      passwords and logins), then set Qt and LibreOffice theming explicitly, fix
      `OnlyShowIn=GNOME` autostart entries, and teach fastfetch about Nitronic.
- [ ] Vendor and rename the small GNOME-branded libraries (gnome-desktop, gnome-bluetooth,
      gnome-menus)
- [ ] Development loop: run the shell nested (`nitronic-shell --devkit`) without logging out
- [ ] Binary cache for Nitronic builds, so machines don't each compile the compositor and shell

## Phase 1: one settings app

**Nitronic Settings** replaces GNOME Settings, GNOME Tweaks and Alacarte (menu editor) with a single
app, organized the way COSMIC Settings is: a short grouped sidebar, each group opening into sub-pages
instead of one long flat list.

Starting point is our `settings/` fork (C, GTK4/libadwaita): keep its panels, replace its navigation,
and pull the other apps' functionality in as panels.

| Group | Contains | Comes from |
|---|---|---|
| Network & wireless | Wi-Fi, wired, VPN, proxy | Settings |
| Bluetooth | | Settings |
| Accessibility | | Settings |
| Desktop | Appearance, fonts, wallpaper, panel, overview, workspaces, window behaviour, widgets | Settings, Tweaks, Fonts |
| Displays | | Settings |
| Sound | | Settings |
| Power & battery | | Settings |
| Input devices | Keyboard, shortcuts, mouse, touchpad, tablet | Settings, Tweaks |
| Applications | App menu & folders, default apps, startup apps, permissions | Settings, Alacarte, Tweaks |
| Time & language | | Settings |
| System & accounts | Users, about, sharing, privacy, system logs | Settings, Logs |

- Tweaks' options become ordinary settings in the right group, not a separate "advanced" app.
- Menu editing is part of Applications (see phase 4).
- Fonts (preview, install) and system logs become pages here instead of separate apps.

## Phase 2: the shell in C

The shell's UI (panel, overview, app grid, quick settings, notifications, menus, lock screen,
login screen, on-screen keyboard, OSDs, screenshot UI) is ~85,000 lines of JavaScript running
on GJS. It gets rewritten in C on top of what's already C: the compositor (`compositor/`, Clutter)
and the shell's C library (`shell/src/`, St widgets).

Done piece by piece so the desktop stays usable every day:

1. Each JS module is rewritten as a C GObject in `shell/src/`, exposed to the remaining JS through
   GObject introspection, and the JS file is deleted. Leaf pieces first (OSDs, dialogs, status
   indicators, quick settings toggles), then the big ones (panel, app grid, overview, notifications,
   lock and login screen).
2. When no JS is left, `main.js` becomes `main.c`, the shell stops linking GJS, and GJS and
   jasmine-gjs are removed.
3. Extension support goes with the JS (no `extensionSystem`, no `nitronic-extensions` tool).

A rewrite is also the chance to fix what's annoying instead of porting it 1:1; decide per piece.

## Phase 3: one configuration folder

Everything Nitronic stores about a user lives in `~/.config/nitronic/`, as human-readable files.
Switching to or away from Nitronic, backing it up or syncing it means copying one folder, and a
home-manager module only has to write files there.

Today that state is spread over the binary dconf database (`~/.config/dconf/user`),
`~/.config/monitors.xml`, `~/.local/share/gnome-shell/`, `~/.config/gnome-session/`, keyring
and per-app files.

- GSettings supports pluggable backends, and GLib ships a keyfile backend. Nitronic's own components
  and apps read and write their schemas through it into `~/.config/nitronic/*.ini`; third-party apps
  keep using dconf for their own settings.
- Move the rest (monitor layout, widgets, app folders, startup apps) under the same folder.
- Define and document the layout and version it, so changes can be migrated.
- First run: import an existing GNOME setup.
- **home-manager module** (`programs.nitronic`) generated from the schemas, writing the same files.

## Phase 4: user-owned app organization

No distro-imposed categories. No Education / Games / Graphics / Internet / Office folders, from
`.desktop` Categories or from GNOME's default app folders. The only folders that exist are the ones
the user creates, plus one:

- **Nitronic**: Nitronic's own apps (Settings, Files, ...), so someone switching over sees one new
  folder instead of a pile of unfamiliar apps. The user can rename, empty or delete it.

Everything else is a flat, alphabetical list until the user organizes it.

- The app grid's folders, the menu shown to any XDG menu reader (a minimal `applications.menu`)
  and Settings → Applications all use the same folder definitions, stored in
  `~/.config/nitronic/` (phase 3).
- Settings → Applications does what Alacarte did: create/rename folders, move apps, hide apps,
  rename apps and change icons. Renames and hides are written as standard `.desktop` overrides
  so other software respects them.
- Newly installed apps land at the top level, never auto-sorted into a folder.

## Phase 5: widgets

Small built-in shell features instead of separate apps, written in C as part of the shell (phase 2),
placed and configured in Settings → Desktop.

| Widget | Replaces |
|---|---|
| Weather | GNOME Weather |
| Clocks: world clocks, timers, alarms (alarms need a small background service) | GNOME Clocks |
| Calendar: upcoming events, quick add | GNOME Calendar |
| System monitor: CPU, RAM, GPU, top processes | GNOME System Monitor |
| Emoji and symbol picker, on a shortcut | GNOME Characters |

## Phase 6: the app suite

Nitronic's own apps, in `apps/<name>/`, each a standalone C program (GTK4, libadwaita) with its own
package (`nitronic-<name>`), so it runs on any desktop and can be installed alone.

| App | Start from | Work |
|---|---|---|
| Files | Nautilus (C, GTK4) | Fork; build quick preview in |
| Text Editor | GNOME Text Editor (C, GTK4) | Fork |
| Console | Ptyxis (C, GTK4) | Fork |
| Video Player | Celluloid (C, GTK4, mpv) | Fork |
| Disks | GNOME Disks (C, GTK3) + Disk Usage Analyzer (Vala) | Port Disks to GTK4, rewrite the usage analyzer in C inside it |
| Image Viewer | Eye of GNOME (C, GTK3) | Port to GTK4 |
| Document Viewer | Evince (C, GTK3) | Port to GTK4 |
| Calculator | GNOME Calculator (Vala) | Rewrite in C |
| Passwords & Keys | Seahorse (Vala, GTK3) | Rewrite in C, GTK4 |
| Music | new | Write in C: library plus open-a-single-file mode (replaces Music and Decibels) |
| Camera | new | Write in C on GStreamer and PipeWire (Snapshot is Rust, Cheese is Vala and abandoned) |

Not in the suite: Contacts, Maps, Web, Connections, Document Scanner, Help and Software. Brave
covers the web, and Nix with nix-flatpak covers installing software.

## Open questions

- Which COSMIC ideas beyond Settings layout are worth taking (panel layout, tiling)?
- Order between the shell rewrite (phase 2) and the suite (phase 6): the suite is independent and
  can start any time.
