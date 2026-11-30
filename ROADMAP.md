# Nitronic roadmap

The goal: a desktop that doesn't have stupid problems. One place to configure it, one
place its configuration lives, an app menu the user organizes, and its own suite of apps.
**Everything Nitronic ships is written in C.**

**GNOME is the floor.** No step may leave Nitronic doing less, or doing it worse, than GNOME
does today: every feature, every piece of hardware and software it supports, every bit of
robustness. A step that removes something either replaces it with something at least as good
or doesn't happen. Extensions are the one deliberate exception (built-ins replace them).

Order: rename and decouple (phase 0) → foundation (phase 1) → consolidate (phase 2) →
settings app (phase 3) → shell rewrite in C (phase 4) → cleanup (phase 6).
The app suite (phase 5) is independent and runs alongside any of them.

## The finished Nitronic

Not GNOME rewritten in C: GNOME's parts, restructured. Roughly 25 processes talking over D-Bus
become five, every component shares one library, and the features people install extensions for
are built in.

| Piece | Today (inherited from GNOME) | Finished |
|---|---|---|
| **Shell** | compositor library + ~85,000 lines of JavaScript on GJS, plus helper processes (calendar server, notifications, screencast, hotplug sniffer, portal helper) | One C process: compositor, panel, launcher, notifications, OSDs, lock screen, widgets. The helpers become modules inside it. |
| **Daemon** | 16 processes (`nitronic-daemon-power`, `-color`, ...), each its own systemd unit | One process with plugins (power, color, media keys, sound, sharing, ...). Rarely used or crash-prone ones (smartcard, printers, mobile broadband) stay separate and optional. |
| **Session** | gnome-session + session-ctl: a session manager from the X11 era wrapped around systemd | systemd does the work. A thin `nitronic-session` starts the target and answers the session-manager API apps call (inhibit, log out). session-ctl merges into it. |
| **Greeter** | GDM: X11, remote displays, XDMCP, multi-seat | A lean fork: Wayland only, local seats only, the shell in login mode as its UI. |
| **Portal** | separate (the portal spec requires it) | Stays separate, slimmed. |
| **Settings** | GNOME Settings' layout | One COSMIC-style app editing `~/.config/nitronic`. |

Underneath all of them:

- **libnitronic**: one shared C library with config access, every D-Bus interface defined once,
  theme tokens and logging. Today the same interface XML is copied into the compositor, portal,
  settings and daemon.
- **One compatibility module**: every `org.gnome.*` name outside software still calls (session
  manager, screensaver, display config, idle monitor, GTK's screenshot call) is answered from one
  place instead of being scattered through every component.
- **One build**: a top-level meson project, so the desktop builds as one unit with one version.

Built in instead of extensions: tiling, panel autohide, a tray for app indicators, optional blur.

Dropped: X11 sessions (X apps keep running through Xwayland), remote display and XDMCP login,
the extension system, GJS, GNOME Software hooks, parental controls and "Wellbeing".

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
| `shell/` | ~85,000 lines of JavaScript (`js/`): the whole UI | Done: rewritten in C (phase 4) |
| `shell/` | GJS, jasmine-gjs, JS tests | Done: removed; tests are C modules and C unit tests |
| `compositor/` | Python test mocks, debug tools, keysym generators | Rewritten in C or deleted |
| `daemon/`, `settings/`, `portal/` | Python test mocks and scenario testers | Rewritten in C or deleted |
| `greeter/`, `session/` | none | |

## Phase 0: rename and decouple

- [x] Import GNOME 51 components, build them from this repo
- [x] Run it as the daily desktop (`services.desktopManager.nitronic.enable` in bagel55/nixos)
- [x] Pass 1: own packages, NixOS module, Nitronic session
- [x] Pass 2: component folders and every executable (`nitronic-*`)
- [x] Pass 3: names that survive the rewrite, in parts:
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
        paths, so Tweaks and other software see the same values. The login screen keeps dconf.
  - [x] Data folders: the shell is `nitronic-shell` (`share/` and `lib/nitronic-shell`, user data in
        `~/.local/share/nitronic-shell`, copied once from `~/.local/share/gnome-shell`), the daemon
        `nitronic-daemon` (folders, library, headers, cache). The shell still also reads
        `gnome-shell/search-providers`, where other software installs.
        The compositor's library (`libmutter-51`) and the greeter's internals (`gdm` user, PAM
        services, `/etc/gdm`) keep their names until phase 2 restructures them.
  - Text in the shell's JavaScript is not rebranded here; it gets the Nitronic name as each piece
    is rewritten in C.
- [x] Pass 4: `XDG_CURRENT_DESKTOP=Nitronic` (login screen `Nitronic-Greeter:Nitronic`), so fastfetch
      and everything else see Nitronic. Software that knows GNOME but not Nitronic keeps its GNOME
      behaviour: `GNOME_DESKTOP_SESSION_ID` keeps Chromium, Electron apps and xdg-open on the
      keyring and GNOME integration, Qt and LibreOffice are set to GTK theming, and desktop entries
      with `OnlyShowIn=GNOME`/`NotShowIn=GNOME` get Nitronic added when the system is built.
      Later: a fastfetch patch so it also shows Nitronic's version.

## Phase 1: foundation

What everything after builds on:

- [ ] libnitronic: shared C library (config access, D-Bus interfaces defined once and generated
      for every component, theme tokens, logging); components drop their copied interface files
  - [x] D-Bus interfaces used by several components live once in `libnitronic/dbus-interfaces`;
        components build from those (18 files; 22 copies dropped)
  - [ ] C library: config access, theme tokens, logging (with the C shell, which is their
        first real user)
- [x] Compatibility module: every `org.gnome.*` alias (bus names, interfaces, schema aliases, unit
      aliases) in one place, documented, so it's clear what exists only for outside software
- [x] CI: GitHub Actions builds every package on each push and weekly against the newest
      nixos-26.11 (`flake.lock`)
- [x] Headless boot test: start the shell with a virtual monitor in CI and fail on errors (`nix build .#checks.x86_64-linux.headless-boot`)
- [x] Development loop: run the shell nested (`nix run .#devkit`) without logging out; `nix develop` for component builds

## Phase 2: consolidate

Each step ships on its own and the desktop keeps working throughout.

- [ ] One build: a top-level meson project with the components as subprojects, one version.
      Done together with the compositor library rename (one version renames `libmutter-51`),
      and wired against the C shell rather than the JS one. Packages stay per component.
- [x] Daemon: the 16 plugin processes become one `nitronic-daemon` with plugins; smartcard,
      printers and mobile broadband stay separate processes (xsettings too, until X11 goes).
      Each plugin keeps its bus name; the login screen runs only the plugins it used to.
      Crash isolation is kept: after a crash the daemon runs each plugin in its own process for
      the rest of the session, restarting a crashed plugin on its own.
  - [ ] Optional: start smartcard, printers and mobile broadband only when that hardware is
        present. Only with hotplug (a reader or modem plugged in later must still work), and
        only if it saves more than a few idle megabytes.
- [x] Session: systemd-native `nitronic-session` (targets, inhibit, log out), with session-ctl folded
      in and the X11-era parts (XSMP, autostart handling systemd already does) removed. XSMP was
      already gone; autostart apps now come from `systemd-xdg-autostart-generator`, and
      `nitronic-session-ctl` ships with the session (the separate package is gone)
- [x] Nitronic itself is Wayland-only, as GNOME is: the compositor and daemon have no X11
      session left upstream, Xwayland runs X apps. The greeter keeps starting other desktops'
      X11 sessions (Xfce, i3, ...) as GDM does.
- [ ] Greeter: keeps everything GDM does (X11 sessions of other desktops, remote login over
      RDP); only dead code goes. Login code is security-sensitive, so changes here get the most
      review and testing.

## Phase 3: one settings app

**Nitronic Settings** replaces GNOME Settings, GNOME Tweaks and Alacarte (menu editor) with a single
app, laid out and organized the way COSMIC Settings is **at every level**:

- the sidebar: a short list of groups instead of one long flat list;
- the groups: each opens into a page of its sub-pages (icon, title, one-line description);
- the sub-pages: split and named the way COSMIC splits them;
- each page: settings arranged, ordered and sectioned the way COSMIC arranges them, with COSMIC's
  conventions for headings, descriptions and where controls sit.

It's already C, so this is the first visible change. Starting point is our `settings/` fork (C,
GTK4/libadwaita): its panels supply the functionality (every setting GNOME has stays available),
but their pages are reorganized to COSMIC's layout rather than kept as GNOME has them. The other
apps' functionality comes in the same way.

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

Progress:

- [x] Sidebar and groups: COSMIC's groups in COSMIC's order (`settings/shell/cc-groups.c`); a
      group opens into a page of its panels, a panel opens on top of it with back to the group.
      Search and opening a panel by name work as before.
- [ ] Sub-pages split and named as COSMIC's
  - [x] Desktop: Wallpaper, Appearance, Window Management (adds GNOME Tweaks' title bar buttons,
        focus mode, action key, centering, attached dialogs), Workspaces; then Notifications and
        Search. Panel and Dock pages come with the C shell (phase 4), which adds those features.
  - [x] Input Devices: Keyboard, Mouse, Drawing Tablet, Touchpad (listed only while a touchpad is
        present). Pointing sticks stay with Mouse.
  - [x] Time & Language: Date & Time, Region & Language, opened directly (not via a System page)
  - [x] System & Accounts: Users, About, Online Accounts, Sharing, Privacy & Security, Wellbeing,
        and Remote Access & Updates (remote desktop, secure shell, software updates)
  - [x] Applications: Default Apps, Startup Apps (new: lists, adds, turns off and removes login
        apps; GNOME had this only in Tweaks), App Settings (per-app permissions)
- [ ] Each page arranged as COSMIC's, page by page (reference: `settings/COSMIC-LAYOUT.md`)
  - [x] Mouse, Touchpad (adds touchpad acceleration, tap and drag, drag lock, gestures)
  - [x] Window Management, Workspaces, Appearance's Mode section
  - [x] Keyboard (adds Typing: repeat delay and rate; Num Lock state at login)
  - [x] Power & battery: one page (battery, devices, power mode, power saving options, general)
  - [x] Wallpaper: fit. Appearance: switch light/dark automatically (sunset to sunrise, in the
        daemon's color plugin)
  - [x] Date & Time: COSMIC's sections (Date & Time, Time Zone, Date & Time Format)
  - [ ] Wallpaper: slideshow from a folder, per-display wallpaper (needs the C shell)
  - [ ] Appearance: interface density (needs toolkit support), theme editing
  - Displays, Sound, Region & Language, Bluetooth, Network, Accessibility already match COSMIC's
    sections; GNOME's extra sub-pages (Accessibility's Seeing, Typing, Zoom, ...) stay

- Tweaks' options become ordinary settings in the right group, not a separate "advanced" app.
- Fonts (preview, install) and system logs become pages here instead of separate apps.
- Desktop options follow what the shell supports, so that group grows with phase 4.

## Phase 4: the shell in C

The shell's UI (panel, overview, app grid, quick settings, notifications, menus, lock screen,
login screen, on-screen keyboard, OSDs, screenshot UI) is ~85,000 lines of JavaScript running
on GJS. It gets rewritten in C on top of what's already C: the compositor (`compositor/`, Clutter)
and the shell's C library (`shell/src/`, St widgets), built as modules on libnitronic: core (window
management policy, workspaces), panel, launcher and app grid, notifications, OSDs, lock screen,
login screen, widgets.

Done piece by piece so the desktop stays usable every day, against a written parity checklist
(`shell/PARITY.md`): every feature GNOME Shell has today, each with how it's tested
(accessibility and the screen reader, input methods, on-screen keyboard, lock screen,
notifications, screenshots and screen recording, multi-monitor, touch and tablet, RTL and
translations, ...). A JS piece is deleted only once its C replacement covers its checklist items.

1. Each JS module is rewritten as a C GObject in `shell/src/`, exposed to the remaining JS through
   GObject introspection, and the JS file is deleted.
2. Order: leaf pieces (OSDs, dialogs, status indicators, quick settings toggles), then the app grid,
   panel, overview, notifications, lock and login screen.
3. The shell's helper processes (hotplug sniffer, notifications and screencast services, portal
   helper) are mostly JS too: rewritten in C as part of this, folded into the shell where they
   don't need their own process.
4. When no JS is left, `main.js` becomes `main.c`, the shell stops linking GJS, and GJS and
   jasmine-gjs are removed. Done: the startup is `ShellMain`, tests are C modules loaded with
   `--automation-module`, and the helpers are C programs. The notifications, screencast and
   screensaver services stay separate processes so their names answer whatever the shell's
   startup is doing and a crashing encoder can't take the shell down; the portal helper keeps
   WebKit out of the shell. The extension system is already gone (loader, downloader,
   `org.gnome.Shell.Extensions`, prefs service, `gnome-extensions` tool and its settings).

Pieces are rewritten the Nitronic way, not ported 1:1. In particular:

### Built in instead of extensions

| Feature | Replaces |
|---|---|
| Tiling (snap layouts, keyboard tiling) | Tiling Shell |
| Panel autohide (hidden, shown in the overview or on hover) | Hide Top Bar |
| Tray for app indicators (StatusNotifierItem) | AppIndicator |
| Optional blur behind the panel and overview | Blur my Shell |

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

## Phase 5: the app suite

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

Not in the suite (yet): Contacts, Maps, Web, Connections, Document Scanner, Help and Software.
They aren't forked, but they keep working on Nitronic exactly as on GNOME; in particular GNOME
Software stays the supported app store and updater until Nitronic has one at least as good.

## Phase 6: cleanup

- [ ] Vendor and rename the small GNOME-branded libraries (gnome-desktop, gnome-bluetooth,
      gnome-menus)
- [ ] Rewrite the remaining non-C tests in C (the daemon's dbusmock tests, ...); a test is
      removed only once its C replacement covers the same cases

## Open questions

- Panel layout: GNOME's single top bar, or COSMIC-style configurable panel and dock?
- Calendar widget: keep evolution-data-server, or something lighter? Lighter only if it keeps
  everything EDS gives today (online accounts, CalDAV, local calendars, reminders).
