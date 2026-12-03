==============
nitronic-shell
==============

-------------------------------
Nitronic's compositor and shell
-------------------------------

:Manual section: 1
:Manual group: User Commands

SYNOPSIS
--------
**nitronic-shell** [*OPTION*...]

DESCRIPTION
-----------
nitronic-shell is the Nitronic desktop's user interface: the top bar, overview,
app grid, notifications, quick settings, and the lock and login screens. It runs
inside Nitronic's compositor as one process that is also the Wayland display
server and window manager.

A session starts it through the systemd user unit ``org.gnome.Shell@user.service``
(``nitronic-shell --mode=user``); the login screen through ``org.gnome.Shell@gdm.service``
(``--mode=gdm``).

OPTIONS
-------
``--mode``\ =\ *MODE*

  Run in session mode *MODE*: ``user`` for a desktop session, ``gdm`` for the
  login screen. Other modes are read from ``modes/`` folders under the data
  directories.

``--list-modes``

  List the session modes and exit.

``--force-animations``

  Animate even where animations are otherwise inhibited, as under software
  rendering.

``--version``

  Print the version and exit.

``--wayland``

  Run as a Wayland compositor.

``--display-server``

  Run as a full display server on the seat, rather than nested.

``--no-x11``

  Don't start Xwayland.

``--wayland-display``\ =\ *DISPLAY*

  The Wayland display name to use.

``--headless``

  Run as a display server without physical monitors.

``--virtual-monitor``\ =\ *WxH*\ [@\ *R*]

  Add a persistent virtual monitor of that size (and refresh rate).

``--devkit``

  Run in a window inside the current session, for development.

``--profile``\ =\ *FILE*

  Record trace instrumentation to *FILE*.

``--debug-control``

  Export the compositor's debug control D-Bus interface.

``--automation-module``\ =\ *FILE*

  Load a test module and run it once the shell has started (hidden; for tests).

``--help``

  Show the options and exit.

ENVIRONMENT
-----------
``G_MESSAGES_DEBUG=nitronic-shell``

  Print the shell's debug messages.

``SHELL_DEBUG``

  A comma-separated list: ``backtrace-warnings`` prints a C backtrace when a
  warning or critical is logged, ``backtrace-segfaults`` on a crash.

SEE ALSO
--------
https://github.com/bagel55/nitronic
