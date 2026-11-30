# Debugging

## Stack traces

The shell is C; debug it like any C program, with gdb or the devkit.

The `SHELL_DEBUG` environment variable can be used to print the C stack
automatically:

 * `backtrace-warnings`: when a warning or critical is logged
 * `backtrace-segfaults`: on segfaults

## Debugging the session's gnome-shell proces

It is possible to attach gdb to the gnome-shell process of the existing
login session (or with the native backend on a tty), but beware: When the
debugger stops the gnome-shell process, the entire session will freeze.

It is necessary to use a second system to continue controlling the
debugger, most conveniently in combination with [screen]:

 1. create a screen session
 2. detach the session
 3. ssh from a second system
 4. resume the screen session
 5. attach gdb to the gnome-shell process

[screen]: https://www.gnu.org/software/screen/
