/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_WALL_CLOCK (shell_wall_clock_get_type ())
G_DECLARE_FINAL_TYPE (ShellWallClock, shell_wall_clock, SHELL, WALL_CLOCK, GObject)

/* Called with the time now, in the local time zone, each time the shown
 * clock's text can have changed: on the displayed minute (or second), on a
 * jump of the wall clock, a time zone change, a format setting change, and
 * when its actor is mapped. */
typedef void (*ShellWallClockFunc) (gpointer   data,
                                    GDateTime *now);

ShellWallClock *shell_wall_clock_get_default  (void);
GTimeZone      *shell_wall_clock_get_timezone (ShellWallClock     *self);
char           *shell_wall_clock_format       (ShellWallClock     *self,
                                               GDateTime          *now,
                                               gboolean            time_only);
void            shell_wall_clock_follow       (ShellWallClock     *self,
                                               ClutterActor       *actor,
                                               ShellWallClockFunc  func,
                                               gpointer            data);
void            shell_wall_clock_set_blanked  (ShellWallClock     *self,
                                               gboolean            blanked);

G_END_DECLS
