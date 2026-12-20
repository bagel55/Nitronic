# Nitronic roadmap

The finished desktop, and where each part of it stands. What Nitronic is and what stays out is
in `Scope.md`; the shell's feature-by-feature checklist against GNOME is `shell/PARITY.md`.

**The goal:** a desktop that holds up beside macOS, GNOME, KDE Plasma and COSMIC and doesn't
have stupid problems. It has one place to configure everything, more control over how it looks
and behaves than any of them, and one folder where its configuration lives as text. Its own apps
cover the basics. It stays fast and quiet on the owner's machines.

**GNOME is the floor.** No step may leave Nitronic doing less, or doing it worse, than GNOME 51:
not in features, not in the hardware and software it supports, not in robustness. A step that
removes something replaces it with something at least as good. Extensions are the one exception;
their features are built in instead.

**Built in, paid for only when used.** Compatibility, features and quality of life are part of
Nitronic itself, never an outside tool to find and install (`Scope.md`). Each one costs nothing
until it's used: a renderer, a service or a dialog starts when its feature is turned on or opened,
and stops when it's off.

**Any distro, more on Nix.** Nitronic runs on any systemd-based distro. Nix users also get the
desktop as code: Settings writes their changes into their Nix config (phase 9, once the
settings layout is final).

**Order.** The phases below are in the order the work makes sense. Each phase builds on the ones
before it, and each step leaves the desktop usable every day. An ask from the owner always goes
first, whatever phase it falls in.

## Where it stands

| Piece | Today | Finished |
|---|---|---|
| **Shell** | One C process: compositor, top bar, overview, app grid, notifications, OSDs, lock and login screen. Tiling, top bar autohide, tray and blur are built in. Helper programs: notifications, screencast and screensaver services, calendar server, hotplug sniffer, captive portal helper. | The same process, proved on the owner's hardware, slimmed, and fully configurable (phases 1, 3, 5). |
| **Compositor** | GNOME's compositor library, renamed in its executables and services; still `libmutter-51` inside | `libnitronic-compositor`, built with the rest as one project (phase 2) |
| **Daemon** | One `nitronic-daemon` with plugins; smartcard, printers and mobile broadband stay separate processes | Those three started only when their hardware is present (phase 6) |
| **Session** | A thin, systemd-native `nitronic-session` | Done; it gains session restore (phase 5) |
| **Greeter** | GDM fork with dead code still in it, internals still named `gdm` | A lean greeter that looks like the user's desktop (phase 8) |
| **Portal** | Separate, as the portal spec needs | Slimmed; it also serves the theme's accent colour and settings (phase 3) |
| **Settings** | One app with COSMIC's groups and most of COSMIC's pages | The configurator for everything (phases 3 and 4) |
| **libnitronic** | Shared D-Bus interface files only | A C library for config access, theme tokens and logging (phase 2) |
| **Apps** | none of its own yet | About ten core apps (phase 7) |

## Phase 1: settle the C shell

The shell's JavaScript was rewritten into roughly 240,000 lines of C in a short burst. Headless
tests cover a lot of it, but the owner's hardware hasn't been through most of it. Before the shell
grows, it should be proved, read over, and cut down.

The phase runs in passes, each one a fresh read of the whole shell, fixing what it finds: faults,
lost GNOME behaviour, leaks, then duplication, dead code and anything a careful upstream reviewer
would send back. It is done when a fresh pass finds nothing of ours worse than a nit, the sanitizer
runs are clean, the code reads as one consistent, mature codebase, and the shell wastes nothing
(below). Only then does phase 2 start.

- [ ] Prove the open `shell/PARITY.md` items on the owner's machines. Each one needs a manual
      check that a headless boot can't make: fullscreen video hides the top bar, combo jack
      prompt, quick settings toggles, the tray with Steam and Discord, touchpad gestures, Xwayland drag and drop, screen recording, Orca, multi-monitor hotplug, RTL, touch.
      The checklist is `shell/PARITY.md` → The owner's ten-minute check; fix
      whatever fails.
- [x] Audit the port. A careful read of each module against the deleted JS (`git show` of the
      deletion commit). Look for behaviours the port dropped, signal handlers left connected after
      their objects die, reference leaks, and duplicated helpers that should be one.
- [x] Run memory-checked headless boots: every test module runs clean under ASan, UBSan and LSan
      (`.#nitronic-shell-sanitized`, `.claude/skills/testing/sanitize.sh`), monitor hotplug included.
  - [ ] The lock screen and the greeter under hotplug: neither is driven headless yet (the greeter
        needs the gdm session mode and GDM's services in a module).
- [ ] Cut what only existed for JavaScript:
  - [x] GObject introspection for the shell and St (`generate_gir`, the typelibs). JavaScript was
        their only user.
  - [ ] The compositor's introspection, if nothing else reads it. No other component reads the
        Meta/Clutter/Cogl GIR.
  - [ ] Code that only served dynamic dispatch from JS: generic property bags, JS-callable helpers
        in `shell-util.c` and `shell-global.c` that C code doesn't call.
- [ ] Rename what still says GNOME where outside software doesn't read it: desktop files such as `gnome-system-panel.desktop.in`, `.doap`
      files, and the translation domains. Translations themselves are kept.
- [ ] Delete what's left of the old layout: the hotplug sniffer if the shell can do its job in
      process (it only sniffs content types for autorun), and stale READMEs and `NEWS` files that
      describe upstream GNOME.
- [ ] Two small faults found while fixing the owner's Unity crash, not yet fixed: a logout during a
      window's close effect hits `g_hash_table_iter_next: version` in `_clutter_actor_stop_transitions`
      (from `on_shutdown`, shell-layout-manager.c, through `clutter_actor_remove_child`); and
      `compositor/src/core/place.c` calls `meta_window_x11_same_application ()` on a non-X11 window
      when a modal dialog denied focus is placed (`meta_window_x11_get_group` assertion; upstream too).
- [ ] Zero waste. Every piece of logic does exactly what it needs to, only exactly when it
      needs to: event-driven, not polled; nothing done while hidden, idle or locked that nobody
      sees; only what changed recomputed; updates coalesced; built lazily, freed when unused.
      Not only the worst offenders: every wakeup, redraw, relayout, allocation, D-Bus call, file
      read, process and byte loaded has to earn its place. Other desktops are no bar here (GNOME
      wastes plenty); their numbers are only a floor check. Measure first (idle wakeups and CPU, frame time and allocations per frame in the overview,
      app grid, workspace switch and blur, memory after start and after an hour of use, startup
      time, binary and library size), beside GNOME Shell where it compares; cut everything that
      doesn't serve the user, then keep the numbers as checks so they can't creep back. Done
      when a fresh pass looking only for waste finds none worth more than a nit.
- [x] Close the tray's legacy XEmbed path: nothing created a `ShellTrayManager` (GNOME kept it
      only for extensions), so no XEmbed icon was ever shown and removing it changed nothing;
      StatusNotifierItem (`ShellTrayArea`) is the tray. Wine's tray icons are still XEmbed (its
      SNI driver is unmerged), so Battle.net's icon lands in Wine's own tray window, as before
      and as under GNOME; showing XEmbed icons would be a new feature, not a restored one.

## Phase 2: foundation

The base that the configurator, the apps and later cleanups are built on.

- [ ] **libnitronic as a library.**
  - [ ] Config access: read and write `~/.config/nitronic`, watch it, and reload live.
  - [ ] Theme tokens (phase 3).
  - [ ] Structured logging into the journal, with one debug switch for every component.
  - [ ] Generated D-Bus code for the shared interfaces, which already live once in
        `libnitronic/dbus-interfaces`.
  - [ ] Each component drops its own copy of these as it moves over.
- [ ] **One build.** A top-level meson project with the components as subprojects and one
      version number. Packages stay separate per component.
- [ ] **Compositor library renamed:** `libmutter-51` becomes `libnitronic-compositor`, with its
      headers and pkg-config name. This happens in the same step as one build, since one version
      renames it.
- [ ] **Vendor the small GNOME libraries:**
  - [ ] gnome-desktop: thumbnails, the wall clock, the XKB info, rr-config. Only what's used comes
        in.
  - [ ] gnome-bluetooth: Settings still uses it. The shell already talks to BlueZ itself.
  - [ ] gnome-menus: replaced by the app folders in phase 4.
  - [ ] Each comes in under Nitronic's name, trimmed to what's called.
- [ ] **Greeter internals renamed** where only Nitronic reads them: the `gdm` user and group,
      `/etc/gdm`, PAM service names. A NixOS migration in `nix/nixos` keeps the owner's existing
      state working.
- [ ] **One test command:** `nix flake check` runs every component's unit tests and the headless
      shell tests, and the existing CI runs the same command.
- [ ] **Runs on any distro** (`Scope.md`):
  - [ ] Builds with plain meson against distro libraries. Nix recipes stay the reference build.
  - [ ] What `nix/nixos` sets up today has a distro-neutral install: systemd units, PAM files,
        D-Bus and polkit policy, the greeter's user, session files, and the compatibility aliases.
        The NixOS module installs the same files.
  - [ ] No hard-coded `/run/current-system` or store paths outside the Nix integration.
  - [ ] Native packages for Arch, Fedora and Debian/Ubuntu, built from the same tree.
  - [ ] A headless boot check in a container for each, run locally. No new CI.
- [ ] **Screenshot baselines** for the headless tests, so a UI change shows up as an image diff.

## Phase 3: the theme engine

Everything visual comes from one set of tokens, so one change restyles the shell, GTK and
libadwaita apps, Qt apps, the greeter and the terminal together. This is what the configurator
(phase 4) edits.

- [ ] **Tokens:**
  - [ ] Colours: accent, background and surface levels, text, borders, success, warning and
        error, each with light and dark values.
  - [ ] Shape: corner radii (small, medium, large, window), border widths, spacing scale, density.
  - [ ] Depth: shadows and blur strength.
  - [ ] Type: interface, document, monospace and title fonts with sizes.
  - [ ] Motion: durations and easing curves.
  - [ ] Stored as a text theme file in `~/.config/nitronic/theme/`. A theme is one file you can
        share.
- [ ] **The shell styles itself from tokens at runtime.** The compiled `.scss` becomes a
      stylesheet generated from the tokens, so a change shows on the desktop at once with no
      rebuild. High contrast is a token set, not a separate stylesheet.
- [ ] **Apps follow:**
  - [ ] libadwaita and GTK4 get the accent colour through the portal's appearance settings,
        and the full palette through a generated `gtk.css` (COSMIC's method).
  - [ ] GTK3 apps get the same palette through adw-gtk3 colours.
  - [ ] Qt apps get it through a generated Qt palette and colour scheme, so Qt apps stop looking
        foreign.
  - [ ] Terminals get it through a generated palette for Console and any app that reads one.
  - [ ] A switch per toolkit to opt out.
- [ ] **Wallpaper colours:** an option to pick the accent and palette from the wallpaper, as
      Material You and KDE do.
- [ ] **Icons, cursors and sounds** are part of a theme too: icon theme, cursor theme and size,
      sound theme and which events make sounds.
- [ ] **Light and dark** are two halves of every theme. They switch on a schedule, at sunset, or
      with the system, which the daemon's colour plugin already does.

## Phase 4: the configurator

Nitronic Settings becomes the place where every part of the desktop is configured. It gives far
more control than COSMIC, and every option has a sensible default, so nobody has to touch any of
it. Three rules hold across all of it:

- **Live.** Every change shows on the desktop as it's made.
- **Text.** Every setting is also a line in a documented file in `~/.config/nitronic`. Editing
  the file changes the desktop too.
- **Reversible.** Every page can reset to defaults. Whole-desktop profiles can be saved,
  switched and shared.

### First: learn how big settings stay easy

This phase grows Settings from GNOME's few dozen options to many hundreds. That only works if
people can still find and understand them, so the craft gets learned before the pages grow, and
every page in this phase is built and judged against it.

- [ ] **The fundamentals.** The craft itself, learned from the interaction-design and
      usability field rather than from any one desktop: how people form a mental model of an
      app and look for things in it; information architecture (grouping, depth versus breadth,
      information scent, card sorting); recognition over recall and progressive disclosure;
      visual grouping and hierarchy; consistency and predictable controls; choosing defaults;
      and writing labels and descriptions in plain, consistent words. The classic sources
      (Norman, Nielsen's heuristics, Krug, the GNOME, Apple and KDE human interface
      guidelines) and the usability research behind them.
- [ ] **The references, through that lens.** COSMIC first: its Settings already configures a
      desktop shell well (panel, dock, workspaces, window management), which is the part
      Nitronic grows most. Then macOS, KDE Plasma (the warning case: much control, hard to
      find), GNOME and Windows: what each got right and wrong by the fundamentals, and what
      their users and bug trackers complained about.
- [ ] The findings from both go into the interface skill, so every later page is built from
      them.
- [ ] **A plan for the whole app.** From that research: Settings' groups and pages, where every
      planned option in this phase belongs, and a word list for the names and descriptions,
      added to `Terms.md`. Pages added later follow it, and the plan changes when a page shows
      it was wrong.

### The settings app itself

- [x] COSMIC's groups in COSMIC's order (`settings/shell/cc-groups.c`). A group opens into a page
      of its panels, and a panel opens on top with a back button. Search and opening a panel by
      name work.
- [x] Pages split and named as COSMIC's:
  - [x] Desktop: Wallpaper, Appearance, Window Management, Workspaces, Notifications, Search.
  - [x] Input Devices: Keyboard, Mouse, Drawing Tablet, Touchpad.
  - [x] Time & Language.
  - [x] System & Accounts.
  - [x] Applications: Default Apps, Startup Apps, App Settings.
- [x] Pages arranged as COSMIC's (`settings/COSMIC-LAYOUT.md`): Mouse, Touchpad, Window
      Management, Workspaces, Appearance's Mode, Keyboard, Power & Battery, Wallpaper fit,
      Date & Time. Displays, Sound, Region & Language, Bluetooth, Network and Accessibility
      already match.
- [ ] Settings search that finds every individual option, not just pages.
- [ ] Fonts page: preview, install and remove fonts, and hinting and antialiasing. This replaces
      GNOME Fonts.
- [ ] System logs page: the journal, filtered by boot, app and priority. This replaces GNOME Logs.
- [ ] GNOME Tweaks' remaining options, each moved into its proper page so there's no "advanced"
      app left.

### Appearance

- [ ] Theme editor: every token from phase 3, with a live preview of a window, the top bar and a
      menu as you edit. Themes can be imported, exported and duplicated, and there are built-in
      themes to start from.
- [ ] Interface density (compact, comfortable, spacious) for the shell and the apps that support
      it.
- [ ] Window appearance:
  - [ ] corner radius applied to every window, including Xwayland and server-side-decorated ones,
        with the compositor clipping them;
  - [ ] shadow size and strength;
  - [ ] a border on the active window with its colour and width (COSMIC's active hint);
  - [ ] transparency for inactive windows;
  - [ ] title bar height for server-side decorations.
- [ ] Blur:
  - [x] a switch per group;
  - [ ] strength and brightness;
  - [ ] blur behind any window that asks for it (KDE's blur protocol), with an opt-in list per app.
- [ ] Wallpaper:
  - [ ] slideshow from a folder with an interval;
  - [ ] a different wallpaper per display;
  - [ ] solid colours and gradients;
  - [ ] a dimmed or blurred variant for the overview and the lock screen.

### Layouts: recreate any desktop

The shell's layout is built from a few general parts the user arranges, so GNOME, KDE Plasma,
COSMIC, Hyprland with Waybar, Windows and macOS can each be recreated, and anything in between or
beyond. COSMIC showed the way: its panel and dock settings stretch so far that the two become
nearly the same thing. Nitronic goes all the way and has one.

- [ ] **Layout presets:** one click sets panels, widgets, the overview, Alt+Tab, window buttons
      and hot corners to recreate a popular desktop, as a starting point to edit. A preset is an
      ordinary layout file, so users can share their own.
  - [ ] GNOME (the default), and GNOME 2 / MATE: two panels, menus at top left, a window list at
        the bottom.
  - [ ] KDE Plasma: a bottom panel with Kickoff, a taskbar and the tray.
  - [ ] COSMIC: a top panel and a floating dock, with its workspaces overview.
  - [ ] Windows 11 (centred taskbar, start menu), Windows 10 and Windows 7 (left-aligned taskbar,
        start menu at the corner).
  - [ ] macOS: a top bar with the active app's name, a centred dock with zoom, Spotlight on
        Super+Space, Mission Control as the overview.
  - [ ] Hyprland with Waybar, and i3 or sway with i3bar: a thin top bar of separate status
        widgets, numbered workspaces, automatic tiling, the launcher on a key.
  - [ ] Unity: a launcher down the left edge and a top bar.
  - [ ] Cinnamon and Xfce: a bottom panel with a menu, window list and tray.
  - [ ] elementary OS (Pantheon): a thin top bar and a centred dock.
  - [ ] ChromeOS: a shelf at the bottom with a launcher that opens from it.
- [ ] **Edit mode on the desktop itself** (right-click a panel or the desktop → Edit layout, as
      KDE does): drag panels to edges, drag widgets between and within them, resize, with
      Settings mirroring every change.

#### Panels

There is no separate dock or top bar: there are **panels**, and a user makes as many as they
please. GNOME's top bar is a panel; a dock is a panel with launchers in it; a Windows taskbar is a
panel with a start button, a window list and a tray.

- [ ] Any number of panels, on any edge of any display, or on all displays.
- [ ] Each panel's shape: length (full width, fit to content, or a fixed size), thickness,
      position along the edge (start, centre, end), margin from the edge (attached or floating),
      corner radius, padding, opacity, blur, its own colours and style from the theme.
- [ ] Each panel's behaviour: autohide (never, always, intelligently when a window would cover
      it, or only in the overview, which already exists as `panel-only-in-overview`); reserves
      space or floats over windows; shown in the overview, over fullscreen windows, on the lock
      screen; layer above or below windows.
- [ ] Sections: start, centre and end, each holding widgets in any order, with spacing per
      section. Vertical panels lay the same widgets out vertically.
- [ ] Zoom on hover for launchers, as macOS's dock does, as an option.

#### Controllers

The whole desktop works from a game controller, as well as SteamOS's desktop mode does or better,
so a Steam Deck or a PC on a TV needs no mouse or keyboard. There are two ways to point, and both
are always live: whichever one you touch takes over from where the other left off.

- [ ] **Learn the craft first:** Steam Big Picture and SteamOS, the Xbox and PlayStation
      dashboards, Destiny's cursor (how it slows over a target and is pulled toward it), console
      browsers, and how GTK, libadwaita and AT-SPI expose focus and clickable things. Write the
      findings into the interface skill.
- [ ] **Highlight navigation:** the d-pad moves a highlight through whatever is on screen: the
      app grid, dash, top bar, quick settings, notifications, dialogs, the lock and login
      screens. Inside apps it moves keyboard focus, so GTK and Qt apps work as they do with arrow
      keys and Tab. The highlight is drawn by the shell, large enough to read from a sofa.
- [ ] **Bubble cursor:** the left stick moves a soft round cursor that slows over anything
      clickable and drifts onto it, so small targets are easy to hit. In the shell the targets
      are its own actors; in apps they come from the accessibility tree. The right stick
      scrolls.
- [ ] **Switching between them:** pressing the d-pad while using the cursor highlights the
      nearest target in that direction from the cursor; moving the stick while using the
      highlight picks the cursor up from the highlighted target. No mode switch, no jump.
- [ ] **On-screen keyboard:** opens when a text field gets focus while the controller is in use,
      laid out for a controller, and typed with either the highlight or the cursor. Shoulder
      buttons and triggers for backspace, space, shift and moving the text cursor.
- [ ] **Buttons:** A activates, B goes back or closes, the guide button opens the overview,
      Start opens quick settings; every button can be remapped in Settings.
- [ ] **Hardware:** the Steam Deck's own controls, and Xbox, PlayStation, Switch and generic
      pads over USB and Bluetooth, using SDL's controller mappings so buttons sit where their
      labels say.
- [ ] **Out of the way of games:** while a game or Steam reads the controller, or a fullscreen
      app is focused, the desktop stops listening, except for the guide button to come back.

### Widgets

Everything in a panel is an interchangeable widget, as in COSMIC: the clock, the tray, the
workspaces and the app menu are widgets just as weather is. The same widgets go in panels, on the
desktop, in the overview's regions and in scenes, so there is one kind of part everywhere. Each
widget has its own settings, and several of one widget can show different things (two clocks in
two time zones).

- [ ] **Launching:** the overview button (GNOME's Activities), an app menu button with a choice of
      menu (a Windows-style start menu, KDE's Kickoff, a categories menu, the launcher popup, or
      the app grid), app launchers and pinned apps (the dash), a window list or taskbar (grouped
      or not, icons only or with titles, previews on hover).
- [ ] **Workspaces:** dots (GNOME), numbers (Hyprland), names, or live thumbnails, with scroll and
      click to switch.
- [ ] **Status:** clock with a format string and the calendar, the tray, quick settings and its
      status icons, each status icon on its own if wanted (Waybar-style: battery, network, volume
      as separate widgets), notifications, keyboard layout, media controls.
- [ ] **Information:** system monitor (graphs or text), weather, world clocks and timers,
      upcoming events, battery percentage (phase 5 builds the bigger ones).
- [ ] **Layout:** spacer, flexible spacer, separator.
- [ ] **Custom:** a widget that shows a command's output, refreshed on an interval or on a signal,
      and runs an action on click or scroll (Xfce's genmon, Waybar's custom modules). It covers
      what isn't built in, and it's the honest replacement for small extensions.
- [ ] **Quick settings:** reorder and hide tiles, choose which sliders show, per-app volume inside
      the volume tile.

### Overview, app grid and launcher

The overview is built the same way: a set of **views** the user places into an arrangement, over
as many **stages** as they want.

- [ ] **Views:** the window picker (GNOME's first stage), the app grid (GNOME's second stage), a
      workspace selector (thumbnails, as a strip or a grid), search results, the launcher (a
      wofi- or Spotlight-style list), the dash, and any widget.
- [ ] **Arrangement:** each stage is a layout of regions the user divides and fills, for example
      the app grid across the bottom half, the window picker top left and workspaces top right.
      Any view can be in any region of any stage.
- [ ] **Stages:** one, two or more, with what moves between them: Super again, a gesture, a
      button, scrolling. GNOME's two stages are the default; one stage with everything in it is
      as valid as a launcher-only overview.
- [ ] **Typing:** what typing does in each stage: search in place, open the launcher over it (as
      GNOME does), filter the window picker, or nothing.
- [ ] **What Super does,** and what Super+A, Super+Tab and the hot corner open: any stage, the
      launcher, a menu, or nothing.
- [ ] **Each view's own settings:** window picker layout (natural or grid) and window titles;
      app grid rows, columns or icon size, labels, page or scroll, folder style; workspace
      selector size and position; background blurred, dimmed or plain.
- [ ] **The launcher** also works on its own (Super+Space by default) over the desktop, with the
      same search providers, a calculator and unit conversion.
- [ ] **Search providers:** order, enable and disable. This exists today and moves onto the new
      pages.
- [ ] **Window switching** as one more place for views: Alt+Tab can be GNOME's app switcher,
      Windows' window thumbnails, KDE's grid, or a list.

### App menu and folders

The app grid has no distro-imposed categories, only the folders the user makes. The one
exception is a **Nitronic** folder holding Nitronic's own apps, so someone switching over sees one
new folder instead of a pile of unfamiliar apps. The user can rename, empty or delete it.
Everything else is a flat, alphabetical list until the user organizes it.

- [x] No default folders. The grid's own folders work: drag to make, rename, take out.
- [ ] Folder definitions stored in `~/.config/nitronic/`, shared by the grid, Settings →
      Applications, and a minimal `applications.menu` for any XDG menu reader.
- [ ] Settings → Applications does what Alacarte did: make and rename folders, move apps, hide
      apps, rename them and change their icons. Renames and hides are written as standard
      `.desktop` overrides so other software respects them.
- [ ] The Nitronic folder. Newly installed apps land at the top level, never sorted into a folder.

### Windows and tiling

- [x] Tiling with layouts, edges, snap assistant, keyboard moves, gaps.
- [ ] Layout editor: draw your own tiling layouts per display (as Windows' FancyZones does) and
      pick them per workspace.
- [ ] Optional automatic tiling: new windows tile on a workspace that has it on, with the
      keyboard moves of a tiling window manager. Floating stays the default.
- [ ] **Window rules** per app, matched by app ID, title or class:
  - [ ] open on a workspace or display;
  - [ ] size and position;
  - [ ] floating or tiled, always on top, sticky on all workspaces;
  - [ ] opacity;
  - [ ] no decorations;
  - [ ] skip the taskbar;
  - [ ] focus-stealing behaviour.
  - [ ] Settings can make a rule from a running window.
- [ ] Title bar buttons and their order (minimize and maximize shown by default). Double-click,
      middle-click and scroll actions on title bars.
- [ ] Focus: click, sloppy or mouse, with a delay; raise on focus; cursor follows focus.
- [ ] Alt+Tab: apps or windows, current workspace or all, with or without previews. Thumbnails
      by default.
- [ ] Workspaces:
  - [ ] dynamic or a fixed number;
  - [ ] horizontal or vertical (vertical is COSMIC's choice);
  - [ ] on the primary display only, or on all displays;
  - [ ] wrap-around;
  - [ ] names.

### Motion

- [ ] A global animation speed, and each animation (window open and close, minimize, maximize,
      workspace switch, overview, menus, notifications) set on its own: on or off, duration,
      curve. Reduced motion is still honoured system-wide.

### Input and gestures

- [ ] Every shortcut editable, including all the shell's and the compositor's, with conflict
      detection and chords (press one shortcut, then another).
- [ ] Gestures: every touchpad and touchscreen gesture (three and four fingers, pinch, edge
      swipes) mappable to any action.
- [ ] Hot corners and screen edges: an action per corner and edge, with a delay and pressure.
- [ ] Mouse buttons: extra buttons mappable to actions.
- [ ] Keyboard layout remembered per window, as an option.

### Notifications and OSDs

- [ ] Banner position (any corner or top centre), duration, maximum on screen.
- [ ] Notifications grouped by app in the list.
- [ ] Do Not Disturb on a schedule, and automatically while sharing the screen or running a
      fullscreen game.
- [ ] Per-app rules: banners, sounds, on the lock screen, priority. Per-app settings exist; the
      rules add to them.
- [ ] OSD position and size.

### Lock screen and login

- [ ] Clock style and position, what the lock screen shows (notifications, media), the
      wallpaper and its blur.
- [ ] The greeter takes the user's theme, wallpaper and display layout once they've logged in
      (phase 8).

### System

- [ ] **System and updates.** Settings → System shows the OS, when it was last updated, and on
      NixOS the current generation and its age.
  - [ ] An update button updates the system and shows its progress.
  - [ ] A notification says when a reboot is needed.
  - [ ] On NixOS, the previous generation can be rolled back to.
  - [ ] On other distros the button uses the distro's own updater through PackageKit. On NixOS,
        where GNOME Software can't update the system, it runs the configured update command.

### Profiles and text

- [ ] Profiles: a snapshot of the whole desktop's configuration, saved, switched, exported and
      shared. Display layouts become profiles too: a docked laptop and the same laptop on its
      own switch automatically.
- [ ] Import from GNOME (dconf) and COSMIC's config at first login, so switching over keeps the
      user's setup.
- [ ] A user stylesheet for the shell (`~/.config/nitronic/shell.css`), applied over the theme,
      with the shell's style classes documented. It's for anything the configurator doesn't
      reach.

## Phase 5: shell features and quality of life

What people leave GNOME over, and what the best desktops do that GNOME doesn't. Each item keeps
GNOME's behaviour as the default where GNOME had one.

### GNOME's stupid problems

- [ ] A newly opened window gets focus instead of a "is ready" notification, with
      focus-stealing prevention that still stops genuine theft.
- [ ] Minimize and maximize buttons by default.
- [ ] Xwayland apps sharp at fractional scales: native Xwayland scaling on by default.
- [ ] Hibernate and hybrid sleep in the power menu when the system supports them. Restart into
      firmware setup or another boot entry from the restart dialog (systemd-boot exposes these).
- [ ] Battery percentage in the top bar, as an option. Battery charge limit, where the hardware
      has one.
- [ ] Windows reopen where they were: the compositor remembers each app's last size, position,
      workspace and display, since Wayland apps can't.

### New, built in

- [ ] Clipboard history: a popup on a shortcut, pinned items, excluded apps such as password
      managers, cleared on lock as an option.
- [ ] Session restore: the apps open at logout come back at login. This uses the Wayland
      session-management protocol where apps support it, and relaunch-only where they don't.
- [ ] Idle inhibit ("keep awake") as a quick settings tile.
- [ ] Screenshot markup: arrows, boxes, text, blur and crop before saving or copying. A colour
      picker on a shortcut.
- [ ] Screen recording: a region or one window, system audio and microphone, choice of format.
- [ ] Night light with a schedule and strength, in quick settings (exists; it moves into the new
      pages).
- [ ] VRR and HDR switches per display in Displays, with HDR brightness and SDR content
      brightness. GNOME added these; Nitronic keeps them and puts them in plain view.

### Widgets

The bigger widgets: small built-in features instead of separate apps. Like every widget
(Layouts → Widgets) they go in any panel, on the desktop, in the overview or in a scene.

| Widget | Replaces |
|---|---|
| Weather | GNOME Weather |
| Clocks: world clocks, timers, alarms (alarms need a small background service) | GNOME Clocks |
| Calendar: upcoming events, quick add, on evolution-data-server | GNOME Calendar's quick view |
| System monitor: CPU, RAM, GPU, network, top processes | the panel half of System Monitor |
| Emoji and symbol picker, on a shortcut | GNOME Characters |

Calendar stays on evolution-data-server. Something lighter would have to keep online accounts,
CalDAV, local calendars and reminders, and nothing does.

### The living desktop

The desktop becomes a place you can build on, up to a whole themed world. The reference is DEsk
(github.com/fyzugx/DEsk), a skeuomorphic Wayland desktop. Windows are sheets of paper on a
ray-traced walnut desk, lit by one desk lamp. The dock is a drawer, and apps are filed in
binders on a bookcase. Notifications arrive in a post box. Quick settings is a valve-era
control panel with meters, a volume knob, toggle levers for Wi-Fi and Bluetooth, and a key to
unlock the power buttons. Nitronic doesn't copy that look. It makes looks like that buildable
by anyone, on a desktop that stays GNOME-complete underneath.

The design rule: a scene can **dress** any part of the shell, but the shell keeps **doing** the
work. A scene's volume knob is the shell's volume control drawn differently, so accessibility,
keyboard control, the lock screen's security and every behaviour in `shell/PARITY.md` are the
same whatever the scene looks like. Turning a scene off brings back the stock desktop at once.

- [ ] **Live wallpapers built in.** Nitronic plays them itself, with nothing for the user to
      install, in one wallpaper renderer process that runs only while a live wallpaper is set:
  - [ ] Wallpaper Engine compatibility: scene, video and web wallpapers from the user's own Steam
        library, picked in Settings → Desktop → Wallpaper. Start from linux-wallpaperengine (GPL,
        C++), brought into the repo as Nitronic's renderer rather than depended on. Wallpaper
        Engine itself under Proton can't draw a Linux desktop, so this is the route to its
        content. Web wallpapers load WebKit only when one is chosen.
  - [ ] Video wallpapers through GStreamer with hardware decoding.
  - [ ] Shader wallpapers.
  - [ ] Nitronic scenes (below) render in the same process.
- [ ] **Background surfaces for outside programs.** The background and bottom layers of
      wlr-layer-shell in the compositor, open to apps the user allows, so tools made for other
      desktops (mpvpaper, swww, conky-style overlays) still work for whoever prefers them. They
      are a door left open, not how Nitronic's own features are delivered.
- [ ] **The desktop API.** A versioned, documented D-Bus interface that any wallpaper or scene
      can use.
  - [ ] It reads state: volume, media and its artwork, time and weather, apps and the user's
        folders, workspaces, notifications, battery, network, system load.
  - [ ] It performs actions: set the volume, play and pause, launch an app, open a folder,
        switch workspace.
  - [ ] Access is per app, as the portals do it: a wallpaper the user didn't allow can't launch
        anything.
- [ ] **Nitronic scenes.** Nitronic's own scene format.
  - [ ] Layers of images, video, 3D models, shaders, particles and parallax, with lighting.
  - [ ] Interactive objects bound to the desktop API: knobs, levers, sliders, meters, buttons,
        text bound to any state, and app and folder objects.
  - [ ] A scene is one folder that can be shared.
  - [ ] It renders in its own process, so a broken scene can't take the shell down. The shell
        places it per display and passes it clicks that land on the bare desktop.
- [ ] **Scenes dress the shell.** Each shell role can take a scene's look in place of the stock
      one, while the shell keeps its behaviour:
  - [ ] quick settings (DEsk's control panel);
  - [ ] the dock and the app grid (the drawer, the bookcase of binders);
  - [ ] the notification list and banners (the post box and its letters);
  - [ ] the clock and calendar;
  - [ ] the lock screen;
  - [ ] window frames and the minimize and close animations (paper sheets that fold away);
  - [ ] the scene's lighting and shadows cast over windows, so everything sits in one room.
  - [ ] Every dressed control keeps its accessible name and keyboard path. A scene that leaves
        a role undressed gets the stock look there.
- [ ] **Scene editor** in Settings → Desktop.
  - [ ] Place, size and style objects on a live preview of the desktop.
  - [ ] Bind objects to state and actions, and assign them to shell roles.
  - [ ] Start from built-in scenes: one plain, one skeuomorphic desk to show what's possible.
  - [ ] A scene can also be written by hand as text.
- [ ] **Costs nothing when unseen.**
  - [ ] Scenes and live wallpapers pause when the desktop is covered or a window is fullscreen.
  - [ ] They drop to a frame-rate cap on battery.
  - [ ] They fall back to a still frame in power saving mode, or on a machine without a GPU, as
        DEsk's 2D fallback does.
  - [ ] The cap and the fallback are configurable.

## Phase 6: performance

Measured, not guessed. The testing skill gets a benchmark script, and each number is tracked
before and after a change that could move it.

- [ ] **Baseline measurements:**
  - [ ] the shell's idle memory;
  - [ ] the time from login to a usable desktop;
  - [ ] frame times opening the overview and app grid and switching workspaces;
  - [ ] input latency;
  - [ ] the daemon's and the helpers' idle memory.
- [ ] **Off means not running:** every optional feature (live wallpapers and scenes, the
      clipboard history, widgets, the alarm service, the wallpaper renderer's WebKit) starts only
      when turned on and exits when turned off. Check it with the idle process list and memory
      after turning each one on and off.
- [ ] **Lazy creation:** the on-screen keyboard, screenshot UI, magnifier, switchers, app grid
      pages and dialogs are built when first used, not at startup.
- [ ] **Icons and textures:** one cache across the overview, dash, grid and switchers, sized to
      need.
- [ ] **Blur** costs nothing when nothing behind it moves. Damage tracking already avoids stale
      pixels; also skip the blur pass entirely when its region is unchanged.
- [ ] **Compositor:** direct scanout of fullscreen windows; triple buffering only where it helps;
      VRR for fullscreen games; overlay planes for video.
- [ ] **Daemon:** start smartcard, printers and mobile broadband only when that hardware is
      present, with hotplug, so a reader or modem plugged in later still works.
- [ ] **Startup:** the session's units start in parallel where they can. Nothing waits on a
      timeout.
- [ ] Profile the slowest path the owner hits with Sysprof, and fix the top of the profile each
      time.

## Phase 7: the app suite

Nitronic's own apps, in `apps/<name>/`. Each is a standalone GTK4 and libadwaita program with its
own package (`nitronic-<name>`), so it runs on any desktop and can be installed alone. They follow
the theme engine and live in the Nitronic folder. This work is independent of the other phases,
so it can run alongside any of them.

| App | Start from | Work |
|---|---|---|
| Files | Nautilus (C, GTK4) | Fork. Quick preview with the space bar (as Sushi did), a split view, and an optional path bar you can type into. |
| Text Editor | GNOME Text Editor (C, GTK4) | Fork. A minimap, and a project sidebar for folders. |
| Console | Ptyxis (C, GTK4) | Fork. Its palette comes from the theme. |
| Image Viewer | Loupe (Rust, GTK4) | Fork. Basic edits: crop, rotate, resize. |
| Document Viewer | Papers (C and Rust, GTK4) | Fork. Annotations and form filling, as Evince had. |
| Video Player | Celluloid (C, GTK4, mpv) | Fork. |
| Music | new | Write: a library, plus an open-a-single-file mode. Replaces both Music and Decibels. |
| Camera | Snapshot (Rust, GTK4) | Fork. |
| Calculator | GNOME Calculator (Vala, GTK4) | Fork. |
| Disks | GNOME Disks (C) and Disk Usage Analyzer (Vala) | Fork Disks, on GTK4, with the usage analyzer inside it. |
| System Monitor | GNOME System Monitor (C++, GTK4) | Fork. Processes, resources, file systems. The widget covers the quick look; this covers killing and inspecting processes. |
| Passwords & Keys | Seahorse (Vala, GTK3) | Fork, port to GTK4. |

### The look: logo and icons

The look is in `Scope.md` → The look. The icons come before the apps ship, so each app arrives
in its own icon.

- [ ] Learn the craft first: GNOME's app icon guidelines (grid, perspective, palette), Apple's
      Big Sur icon grid and lighting, and how metal finishes are drawn so they read at 16 px as
      well as 512 px without turning into noise. Write the findings into the interface skill.
- [ ] The logo: a Nitronic mark in brushed steel, simple enough to work as a single-colour
      symbol (boot splash, fastfetch, the top bar).
- [ ] An icon template: shape, corner radius, light direction, the steel gradient and its
      light and dark variants, so every icon is drawn from the same parts.
- [ ] An icon for each app in the suite and for Settings, each with a symbolic version.

Not in the suite: Contacts, Maps, Web, Connections, Document Scanner, Help, Software. They aren't
forked, but they keep working on Nitronic exactly as on GNOME. GNOME Software stays the store for
Flatpak apps.

## Phase 8: login and boot

- [ ] **Greeter:**
  - [ ] delete what's dead in the GDM fork, while keeping every working path: other desktops'
        X11 sessions, remote login over RDP, smartcard, fingerprint;
  - [ ] login code is security-sensitive, so every change here gets a critic's review and a
        headless login test.
- [ ] **The greeter looks like the user's desktop:** the last user's theme, wallpaper, accent
      and display layout, copied where the greeter can read them at logout.
- [ ] **Flicker-free boot:** firmware logo to Plymouth to the greeter to the session with no
      black flash or mode change, at the display's native mode.
- [ ] **Fast login:** the desktop is usable within a measured target after the password, with the
      shell drawn before slow services finish.

## Phase 9: everything in one folder

Everything Nitronic stores about a user lives in `~/.config/nitronic/`, as human-readable files.
Switching to or away from Nitronic, backing it up or syncing it means copying one folder.

- [x] The settings of every component, as `<component>.ini`, written by Nitronic's own settings
      backend with a one-time import from dconf. `org.gnome.desktop.*` stays in dconf for GTK and
      outside software, with aliases so both see the same values.
- [ ] Monitor layout (from `~/.config/monitors.xml`), app folders, widgets, layouts (panels and the overview), window rules,
      themes and profiles. Each moves as the piece that owns it is built.
- [ ] A documented, versioned layout, with migrations when it changes.

### Nix: the desktop as code

Nitronic runs on any distro, and on Nix it goes further: the one folder can also be one Nix file.

- [ ] A **home-manager module** (`programs.nitronic`) generated from the schemas, so any Nix
      user (NixOS, or home-manager on another distro) can declare their whole desktop.
- [ ] The owner's `nixos` config sets Nitronic options through that module rather than raw keys.
- [ ] **Settings writes back to the Nix file.**
  - [ ] When the desktop is declared through the module, a change in Settings applies live, as
        it does anywhere. It is also written into the user's own `.nix` files, wherever they
        are and however they're laid out.
  - [ ] **Finding the right place: proposed once, then known.**
    - [ ] **Setup:** the first time, the Nix tab finds the config (the flake or `configuration.nix`
          and `home.nix`) and follows its imports. It asks the evaluated config which file and
          line set each option (`definitionsWithLocations`). That catches what reading imports by
          hand would miss: imports built by functions, flake inputs and `mkIf` branches.
    - [ ] From that, it proposes a map. Each option's home is the file that already sets it. New
          values go to the file that holds the most Nitronic options, in the same style (nested
          or dotted). The user accepts it, or moves any option or group to another file.
    - [ ] **After setup:** the map is saved, and every write follows it without asking. It's
          rechecked after each rebuild. When an import or file the map points at is gone or
          moved, Settings proposes the change instead of guessing.
    - [ ] A value Settings can't write safely (computed by a function, `mkIf`/`mkMerge`, `lib.mkForce`,
          `let` bindings, set in more than one file) is never guessed at. Settings shows where it's
          set and why it can't change it there, with a button to open that file at that line.
  - [ ] The edit goes through a Nix syntax tree, so comments, formatting and ordering are kept,
        and the result is re-evaluated before it's saved. If it doesn't evaluate, nothing is
        written.
  - [ ] Without this, home-manager's read-only store links would refuse the write, and the next
        switch would silently revert it.
  - [ ] If the config is a git repo, Settings can also commit the change, and optionally push
        it. This matters for setups like the owner's, where `update` pulls the config from
        GitHub.
- [ ] **A Nix tab in Settings**, shown only when Nix is present.
  - [ ] It holds what only a Nix config can set, written back the same way. That covers the
        desktop's NixOS options: the greeter, auto-login, enabled services, fonts and the session's
        packages.
  - [ ] It holds the setup and the saved map: which files Settings found, what each one declares,
        and where each option will be written. It can be edited, or proposed again, at any time.

## Phase 10: polish

Done throughout, closed out here.

- [ ] The screen reader: every element of the shell and Settings labelled and keyboard-reachable,
      checked with Orca end to end.
- [ ] RTL and every translation shipped with GNOME kept working. New strings marked for
      translation.
- [ ] Touch and tablet: the shell usable on a touchscreen with the on-screen keyboard.
- [ ] Help: a short, built-in "what's different from GNOME" page for someone switching.
- [ ] fastfetch shows Nitronic's version.

## Done

Kept as a summary; details are in git history and `shell/PARITY.md`.

- GNOME 51's components imported, renamed, and built from this repo as Nix packages, with a
  NixOS module. Nitronic is the owner's daily desktop through `bagel55/nixos`.
- `XDG_CURRENT_DESKTOP=Nitronic`, `io.github.bagel55.Nitronic.*` names everywhere. GNOME's names
  that outside software calls are kept as aliases in one place (`COMPAT.md`,
  `nix/nixos/compat.nix`).
- Settings live in `~/.config/nitronic` through Nitronic's own settings backend.
- The daemon's sixteen processes became one with plugins, with crash isolation.
- The session is systemd-native. Nitronic itself is Wayland-only; X apps run through Xwayland.
- The shell is C: no JavaScript and no GJS. Tests are C modules (`--automation-module`). The
  extension system is gone; tiling, top bar autohide, the tray and blur are built in.
- Settings has COSMIC's structure, with Startup Apps and Tweaks' window options added.
- CI builds every package on each push and weekly against the newest nixos-26.11, with a
  headless boot check. `nix run .#devkit` runs the shell nested.
