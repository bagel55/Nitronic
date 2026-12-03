/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* Where the screen time code gets the time, timers and the user's idleness
 * from. The default reads the real clocks and the compositor's idle monitor;
 * unit tests pass their own to simulate hours of use instantly. */

typedef void (*ShellScreenTimeWatchFunc) (gpointer user_data);

typedef struct
{
  double (*get_real_time)          (gpointer data);   /* seconds since the epoch */
  double (*get_monotonic_time)     (gpointer data);   /* seconds */
  guint  (*timeout_add_seconds)    (guint                    seconds,
                                    GSourceFunc              func,
                                    gpointer                 func_data,
                                    gpointer                 data);
  guint  (*time_change_notify)     (GSourceFunc              func,
                                    gpointer                 func_data,
                                    gpointer                 data);
  void   (*source_remove)          (guint                    id,
                                    gpointer                 data);
  /* One idle watch at a time; fires each time the user has been idle for msec */
  guint  (*add_idle_watch)         (guint64                  msec,
                                    ShellScreenTimeWatchFunc func,
                                    gpointer                 func_data,
                                    gpointer                 data);
  /* One-shot: fires the next time the user is active */
  guint  (*add_user_active_watch)  (ShellScreenTimeWatchFunc func,
                                    gpointer                 func_data,
                                    gpointer                 data);
  void   (*remove_watch)           (guint                    id,
                                    gpointer                 data);
} ShellScreenTimeClock;

const ShellScreenTimeClock *shell_screen_time_clock_get_default (void);

G_END_DECLS
