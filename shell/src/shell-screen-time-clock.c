/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The default clock for screen time: the real and monotonic clocks, GLib
 * timers and the compositor's idle monitor (shell-screen-time-clock.h).
 * Replaces the default clocks in js/misc/breakManager.js and
 * js/misc/timeLimitsManager.js.
 */

#include "config.h"

#include <meta/meta-backend.h>
#include <meta/meta-idle-monitor.h>

#include "shell-global.h"
#include "shell-screen-time-clock.h"
#include "shell-time-change-source.h"

static double
default_get_real_time (gpointer data)
{
  return (double) g_get_real_time () / G_USEC_PER_SEC;
}

static double
default_get_monotonic_time (gpointer data)
{
  return (double) g_get_monotonic_time () / G_USEC_PER_SEC;
}

static guint
default_timeout_add_seconds (guint       seconds,
                             GSourceFunc func,
                             gpointer    func_data,
                             gpointer    data)
{
  guint id = g_timeout_add_seconds (seconds, func, func_data);

  g_source_set_name_by_id (id, "[nitronic-shell] screen time clock");
  return id;
}

static guint
default_time_change_notify (GSourceFunc func,
                            gpointer    func_data,
                            gpointer    data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GSource) source = shell_time_change_source_new (&error);

  if (!source)
    {
      g_warning ("Screen time: cannot watch for system clock changes: %s", error->message);
      return 0;
    }

  g_source_set_callback (source, func, func_data, NULL);
  return g_source_attach (source, NULL);
}

static void
default_source_remove (guint    id,
                       gpointer data)
{
  g_source_remove (id);
}

typedef struct
{
  ShellScreenTimeWatchFunc func;
  gpointer data;
} Watch;

static void
on_watch (MetaIdleMonitor *monitor,
          guint            watch_id,
          gpointer         user_data)
{
  Watch *watch = user_data;

  watch->func (watch->data);
}

static MetaIdleMonitor *
idle_monitor (void)
{
  return meta_backend_get_core_idle_monitor (shell_global_get_backend (shell_global_get ()));
}

static Watch *
watch_new (ShellScreenTimeWatchFunc func,
           gpointer                 func_data)
{
  Watch *watch = g_new (Watch, 1);

  watch->func = func;
  watch->data = func_data;
  return watch;
}

static guint
default_add_idle_watch (guint64                  msec,
                        ShellScreenTimeWatchFunc func,
                        gpointer                 func_data,
                        gpointer                 data)
{
  return meta_idle_monitor_add_idle_watch_full (idle_monitor (), msec, on_watch,
                                                watch_new (func, func_data), g_free,
                                                META_IDLE_MONITOR_WATCH_FLAGS_UNINHIBITABLE |
                                                META_IDLE_MONITOR_WATCH_FLAGS_START_NOW);
}

static guint
default_add_user_active_watch (ShellScreenTimeWatchFunc func,
                               gpointer                 func_data,
                               gpointer                 data)
{
  return meta_idle_monitor_add_user_active_watch (idle_monitor (), on_watch,
                                                  watch_new (func, func_data), g_free);
}

static void
default_remove_watch (guint    id,
                      gpointer data)
{
  meta_idle_monitor_remove_watch (idle_monitor (), id);
}

static const ShellScreenTimeClock default_clock = {
  .get_real_time = default_get_real_time,
  .get_monotonic_time = default_get_monotonic_time,
  .timeout_add_seconds = default_timeout_add_seconds,
  .time_change_notify = default_time_change_notify,
  .source_remove = default_source_remove,
  .add_idle_watch = default_add_idle_watch,
  .add_user_active_watch = default_add_user_active_watch,
  .remove_watch = default_remove_watch,
};

const ShellScreenTimeClock *
shell_screen_time_clock_get_default (void)
{
  return &default_clock;
}
