---
paths:
  - "shell/src/**"
  - "shell/tests/**"
---

# The shell's code

- Startup is `ShellMain` (`shell-main.c`): it builds the parts in GNOME's order, wires them together and follows the session mode. Other code reaches the parts through `shell_main_get_panel ()`, `_message_tray`, `_screen_shield`, `_screenshot_ui`, `_osd_window_manager`, `_monitor_labeler`, `_break_manager`, `_time_limits_manager`; `shell_main_notify ()` posts a system notification.
- `main.c` parses options (`--automation-module`, `--devkit`, ...) and runs the compositor's main loop. `SHELL_DEBUG` prints C backtraces.
- The shell logs under the domain `nitronic-shell` (`G_MESSAGES_DEBUG=nitronic-shell` shows its debug lines alone, as GNOME's "GNOME Shell" domain did). A line starts with the part in plain words ("Polkit dialog: ...", never a bare `error->message`). Levels: an optional service that's absent is `g_debug`; a part of the shell that can't work is `g_warning`; `g_message` only for state worth a line in a normal journal. GLib adds the newline.
- The test module API is `shell-automation.h` (the testing skill). Metrics go to `SHELL_PERF_OUTPUT` as JSON, else to stdout.
- `org.gnome.Shell.Eval` stays in the interface for callers and always answers `(false, "")`.
- Helpers that stay their own processes: `dbus-services/` (notifications, screencast, screensaver) and `nitronic-shell-portal-helper.c` (WebKit captive portal window). Their D-Bus names answer even while the shell starts; each quits when the shell goes away.
- Each source file's header comment says what it replaces from GNOME's JavaScript; `shell/PARITY.md` is the feature list with tests.
