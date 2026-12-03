# Compatibility names

Nitronic's own names are `nitronic-*` and `io.github.bagel55.Nitronic.*`. The names below keep
GNOME's spelling only because software outside Nitronic calls them. Nitronic itself never
needs them; drop one only when nothing that's installed still uses it.

Settings in the NixOS module are in [`nix/nixos/compat.nix`](nix/nixos/compat.nix).

## D-Bus

| Name | Who calls it |
|---|---|
| `org.gnome.SessionManager` | apps inhibiting logout and sleep, Steam, browsers |
| `org.gnome.ScreenSaver` | apps inhibiting the screensaver |
| `org.gnome.Shell` (bus name and main interface) | Settings, the portal, scripts |
| `org.gnome.Shell.SearchProvider2` | the interface apps implement for overview search |
| `org.gnome.Shell.Screenshot` | GTK's color picker |
| `org.gnome.Shell.ClocksIntegration`, `.WeatherIntegration` | GNOME Clocks and Weather |
| `org.gnome.Mutter.DisplayConfig` | display tools (`gnome-monitor-config`, ...) |
| `org.gnome.Mutter.IdleMonitor` | Chromium and Electron idle detection |
| `org.gnome.Mutter.ScreenCast`, `.RemoteDesktop`, `.InputCapture` | gnome-remote-desktop and other remote desktop servers |
| `org.gnome.Mutter.ServiceChannel` | Nautilus's file chooser |
| `org.gnome.Settings` (app id) | Nautilus and Online Accounts opening Settings panels |
| `org.gnome.DisplayManager` | gnome-remote-desktop's remote login |
| `org.gnome.ShellKeyGrabber` | the shell's key grabbing interface used by the daemon |

## Settings

| Name | Why |
|---|---|
| `org.gnome.desktop.*` | GTK and apps read these; they stay in dconf |
| `org.gnome.mutter`, `org.gnome.shell`, `org.gnome.settings-daemon.*`, `org.gnome.login-screen` | installed as aliases (`zz-compat-*.gschema.xml`) at Nitronic's paths, for Tweaks and other software |

## systemd units

| Name | Why |
|---|---|
| `gnome-session.target` | alias of `nitronic-session.target`; localsearch orders against it |
| `gnome-session-initialized.target` | alias of `nitronic-session-initialized.target`; ibus orders against it |

## Environment and desktop entries

| Name | Why |
|---|---|
| `GNOME_DESKTOP_SESSION_ID` | Chromium, Electron and xdg-open treat the session as GNOME (keyring, integration) |
| `QT_QPA_PLATFORMTHEME=gtk3`, `SAL_USE_VCLPLUGIN=gtk3` | Qt and LibreOffice keep GTK theming without "GNOME" in the desktop name |
| `OnlyShowIn=GNOME` / `NotShowIn=GNOME` | Nitronic is added next to GNOME in installed desktop entries when the system is built |
| `GNOME_SHELL_SESSION_MODE` | session desktop files pick the shell's mode with it (GNOME Classic's sets `classic`); the session manager carries it into the session (`shell/src/main.c`) |
| `GNOME_SHELL_SLOWDOWN_FACTOR` | slows the shell's animations for debugging, as GNOME's documentation describes (`shell/src/main.c`) |

## Folders

| Name | Why |
|---|---|
| `share/gnome-shell/search-providers` | where apps install overview search providers; read next to `nitronic-shell/` |
| `share/gnome-background-properties` | where wallpaper packs install |

## Other identifiers

| Name | Why |
|---|---|
| geoclue agent `gnome-shell`, app `org.gnome.Shell` | geoclue's configuration allows location access by these ids |
| portal `UseIn=nitronic;gnome` | portal configs written for GNOME still find Nitronic's portal |
| window manager name `GNOME Shell` | the shell's compositor context name (`WM_NAME` in `shell/src/main.c`), published as `_NET_WM_NAME` on X11: Java's toolkit, `wmctrl` and keybinding files (`wm_name="GNOME Shell"`) recognise the window manager by it. It also names the compositor's first journal line ("Running GNOME Shell (using mutter ...)"), which only a compositor change separating the two could rename |
| theme resources `/org/gnome/shell/theme/gnome-shell-{light,dark,high-contrast}.css` | session modes name their stylesheet `gnome-shell.css` (`stylesheetName`), which the shell looks up as `gnome-shell-<variant>.css` in the modes' theme folders and then these resources, and themes written for GNOME import them; built from `nitronic-shell-*.scss` and aliased in `shell/data/nitronic-shell-theme.gresource.xml` |

## Not compatibility, just not renamed yet

Renamed in ROADMAP.md phase 2: the compositor's library (`libmutter-51`, `lib/mutter-51`)
and the greeter's internals (`gdm` user, PAM services, `/etc/gdm`, `libgdm`).
C type and function prefixes (Meta, Shell, St, Gsd, Gdm, ...) are not renamed.
