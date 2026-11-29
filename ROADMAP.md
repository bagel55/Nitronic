# Nitronic roadmap

The goal: a desktop that doesn't have stupid problems. One place to configure it, one
place its configuration lives, an app menu the user organizes, and its own suite of apps.
**Everything Nitronic ships is written in C.**

Order: rename and decouple (phase 0) → infrastructure (phase 1) → settings app (phase 2) →
shell rewrite in C, with app folders and widgets built in (phase 3) → cleanup (phase 5).
The app suite (phase 4) is independent and runs alongside any of them.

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
| `shell/` | ~85,000 lines of JavaScript (`js/`): the whole UI | Rewritten in C (phase 3) |
| `shell/` | GJS, jasmine-gjs, JS tests | Removed once the UI is C |
| `compositor/` | Python test mocks, debug tools, keysym generators | Rewritten in C or deleted |
| `daemon/`, `settings/`, `portal/` | Python test mocks and scenario testers | Rewritten in C or deleted |
| `greeter/`, `session/`, `session-ctl/` | none | |

## Phase 0: rename and decouple

- [x] Import GNOME 51 components, build them from this repo
- [x] Run it as the daily desktop (`services.desktopManager.nitronic.enable` in bagel55/nixos)
- [x] Pass 1: own packages, NixOS module, Nitronic session
- [x] Pass 2: component folders and every executable (`nitronic-*`)
- [ ] Pass 3: names that survive the rewrite, in parts:
  - [x] systemd units and targets (`nitronic-session*.target`, ...); the GNOME names stay as
        aliases for outside units that hook into them (ibus, ...)
  - [x] D-Bus services (`io.github.bagel55.Nitronic.*`): compositor and shell helpers, the settings
        daemon, Settings' helpers. Names outside software calls keep their GNOME names:
        `org.gnome.SessionManager`, `org.gnome.ScreenSaver`, `org.gnome.Shell` and its search-provider
        interface, `org.gnome.Shell.Screenshot` (GTK), `org.gnome.Mutter.DisplayConfig`, `.IdleMonitor`,
        `.ScreenCast`, `.RemoteDesktop`, `.InputCapture`, `.ServiceChannel` (Nautilus),
        `org.gnome.Settings` (Nautilus, Online Accounts) and `org.gnome.DisplayManager` (remote login)
  - [x] Settings schemas renamed to `io.github.bagel55.Nitronic.*` (Compositor, Shell, Daemon, Greeter,
        Session, Settings, Portal) and stored in `~/.config/nitronic/<component>.ini` by Nitronic's own
        settings backend (`settings-backend/`), with a one-time import of existing dconf values.
        `org.gnome.desktop.*` stays in dconf; the old GNOME ids stay installed as aliases at the new
        paths, so extensions and Tweaks see the same values. The login screen keeps dconf.
  - [ ] Data folders (`share/gnome-shell`, `~/.local/share/gnome-shell`, ...)
  - Text in the shell's JavaScript is not rebranded here; it gets the Nitronic name as each piece
    is rewritten in C.
- [ ] Pass 4: `XDG_CURRENT_DESKTOP=Nitronic` without `:GNOME`. First force
      `--password-store=gnome-libsecret` for Brave, VS Code and Vesktop (otherwise they lose saved
      passwords and logins), then set Qt and LibreOffice theming explicitly, fix
      `OnlyShowIn=GNOME` autostart entries, and teach fastfetch about Nitronic.

## Phase 1: infrastructure

Before the rewrite, which means frequent updates:

- [ ] Binary cache: GitHub Actions builds Nitronic and pushes to Cachix, so machines download
      instead of each compiling the compositor and shell (~40 min per update)
- [ ] `stable` tag: machines follow it instead of `main`; it moves only after a build is tried on
      real hardware
- [ ] Headless boot test: start the shell with a virtual monitor in CI and fail on errors
- [ ] Development loop: run the shell nested (`nitronic-shell --devkit`) without logging out

## Phase 2: one settings app

**Nitronic Settings** replaces GNOME Settings, GNOME Tweaks and Alacarte (menu editor) with a single
app, organized the way COSMIC Settings is: a short grouped sidebar, each group opening into sub-pages
instead of one long flat list. It's already C, so this is the first visible change.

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
- Fonts (preview, install) and system logs become pages here instead of separate apps.
- Desktop options follow what the shell supports, so that group grows with phase 3.

## Phase 3: the shell in C

The shell's UI (panel, overview, app grid, quick settings, notifications, menus, lock screen,
login screen, on-screen keyboard, OSDs, screenshot UI) is ~85,000 lines of JavaScript running
on GJS. It gets rewritten in C on top of what's already C: the compositor (`compositor/`, Clutter)
and the shell's C library (`shell/src/`, St widgets).

Done piece by piece so the desktop stays usable every day:

1. Each JS module is rewritten as a C GObject in `shell/src/`, exposed to the remaining JS through
   GObject introspection, and the JS file is deleted.
2. Order: leaf pieces (OSDs, dialogs, status indicators, quick settings toggles), then the app grid,
   panel, overview, notifications, lock and login screen.
3. When no JS is left, `main.js` becomes `main.c`, the shell stops linking GJS, and GJS and
   jasmine-gjs are removed. Extension support goes with the JS.

Pieces are rewritten the Nitronic way, not ported 1:1. In particular:

### App grid: user-owned folders

No distro-imposed categories. No Education / Games / Graphics / Internet / Office folders, from
`.desktop` Categories or from GNOME's default app folders. The only folders that exist are the ones
the user creates, plus one:

- **Nitronic**: Nitronic's own apps (Settings, Files, ...), so someone switching over sees one new
  folder instead of a pile of unfamiliar apps. The user can rename, empty or delete it.

Everything else is a flat, alphabetical list until the user organizes it.

- The app grid's folders, the menu shown to any XDG menu reader (a minimal `applications.menu`)
  and Settings → Applications all use the same folder definitions, stored in `~/.config/nitronic/`.
- Settings → Applications does what Alacarte did: create/rename folders, move apps, hide apps,
  rename apps and change icons. Renames and hides are written as standard `.desktop` overrides
  so other software respects them.
- Newly installed apps land at the top level, never auto-sorted into a folder.

### Widgets

Small built-in features instead of separate apps, placed and configured in Settings → Desktop.

| Widget | Replaces |
|---|---|
| Weather | GNOME Weather |
| Clocks: world clocks, timers, alarms (alarms need a small background service) | GNOME Clocks |
| Calendar: upcoming events, quick add | GNOME Calendar |
| System monitor: CPU, RAM, GPU, top processes | GNOME System Monitor |
| Emoji and symbol picker, on a shortcut | GNOME Characters |

### Everything in one folder

Everything Nitronic stores about a user lives in `~/.config/nitronic/`, as human-readable files.
Switching to or away from Nitronic, backing it up or syncing it means copying one folder, and a
home-manager module only has to write files there.

- Settings move there in pass 3. The rest (monitor layout from `~/.config/monitors.xml`, app
  folders, widgets, startup apps) moves as the pieces that own it are rewritten.
- The layout is documented and versioned, so changes can be migrated.
- **home-manager module** (`programs.nitronic`) generated from the schemas, writing the same files.

## Phase 4: the app suite

Nitronic's own apps, in `apps/<name>/`, each a standalone C program (GTK4, libadwaita) with its own
package (`nitronic-<name>`), so it runs on any desktop and can be installed alone. Independent of the
other phases.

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

## Phase 5: cleanup

- [ ] Vendor and rename the small GNOME-branded libraries (gnome-desktop, gnome-bluetooth,
      gnome-menus)
- [ ] Remove the remaining non-C tests and tools

## Open questions

- Which COSMIC ideas beyond Settings layout are worth taking (panel layout, tiling)?
