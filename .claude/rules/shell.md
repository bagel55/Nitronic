---
paths:
  - "shell/src/**"
  - "shell/tests/**"
---

# The shell's code

- Startup is `ShellMain` (`shell-main.c`): it builds the parts in GNOME's order, wires them together and follows the session mode. Other code reaches the parts ShellMain owns through `shell_main_get_panel ()`, `_message_tray` and `_screen_shield`, and singletons through their `shell_*_get_default ()` (screenshot UI, OSD windows, break and time-limits managers, ...); `shell_main_notify ()` posts a system notification.
- `main.c` parses options (`--automation-module`, `--devkit`, ...) and runs the compositor's main loop. `SHELL_DEBUG` prints C backtraces.
- The shell logs under the domain `nitronic-shell` (`G_MESSAGES_DEBUG=nitronic-shell` shows its debug lines alone, as GNOME's "GNOME Shell" domain did). A line starts with the part in plain words ("Polkit dialog: ...", never a bare `error->message`). Levels: an optional service that's absent is `g_debug`; a part of the shell that can't work is `g_warning`; `g_message` only for state worth a line in a normal journal. GLib adds the newline.
- The test module API is `shell-automation.h` (the testing skill). Metrics go to `SHELL_PERF_OUTPUT` as JSON, else to stdout.
- `org.gnome.Shell.Eval` stays in the interface for callers and always answers `(false, "")`.
- Helpers that stay their own processes: `dbus-services/` (notifications, screencast, screensaver; each embeds `NitronicService` from `nitronic-service.c`, which owns the name, exports the object and quits when the shell goes away) and `nitronic-shell-portal-helper.c` (WebKit captive portal window). Their D-Bus names answer even while the shell starts; each quits when the shell goes away.
- A source file opens with its SPDX line, then a present-tense description of what it holds, ending "Replaces js/ui/x.js." where GNOME had a JS counterpart (how a parity session finds GNOME's file); files kept from GNOME's C keep their copyright block after the description. Headers (`.h`) need only the SPDX line. `shell/PARITY.md` is the feature list with tests.
- Shared helpers, so no file grows its own copy: `shell_global_get_laters ()`, `shell_global_get_scale_factor ()`, `shell_global_launching_from_menu ()`; cached D-Bus properties through `shell_util_dbus_proxy_get_property ()` / `_get_boolean` / `_get_int32` / `_dup_string` (type-checked, NULL-proxy safe); interface descriptions from `shell/data/dbus-interfaces/` through `shell_util_lookup_dbus_interface ()`, never inline XML; `shell_util_lerp ()`, `shell_util_is_rtl ()`, `shell_ease_hide_actor ()`; the session mode's typed getters (`shell_session_mode_get_has_windows ()` ... `_get_unlock_dialog ()`); GSettings schema ids in `shell-schemas.h`.
- GType names are process-wide, so file-private types are `Shell<Name>` too (their function prefixes can stay short). GSources are named `"[nitronic-shell] <what>"`.
- The conventions check (`shell/tests/conventions.py`, `meson test -C <build> conventions`, needs no build) enforces the log prefixes (its `PARTS` list names the parts), the "Replaces" lines (its `NATIVE` list names files with no JS counterpart), the shared helpers above over hand-rolled copies and per-file stage/display/backend wrappers, no inline `<node>` XML in libshell, and no identical static bodies across files; run it before pushing shell/src.
- libshell exports every non-static symbol, so a function shared between files through a private header carries that header's prefix (`screenshot_` for `shell-screenshot-ui-private.h`, `net_` for `shell-network-private.h`, `auth_services_` for `shell-auth-services.h`), and one used by a single file stays static. A split that moves file-private code apart keeps to this, or the library grows unprefixed global names.
