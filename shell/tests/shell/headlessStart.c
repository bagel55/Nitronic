/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests that the shell handles a monitor connected after a headless start. */
#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta-test/meta-test-monitor.h>

#include "shell-global.h"
#include "shell-overview.h"
#include "shell-perf-log.h"
#include "test-util.h"

static MetaTestMonitor *test_monitor;
static gulong monitors_changed_id;

static gboolean monitors_changed;
static gboolean overview_hidden;
static gboolean overview_shown;

static void
on_shutdown (void)
{
  g_clear_pointer (&test_monitor, meta_test_monitor_destroy);
}

static gboolean
connect_monitor (gpointer user_data)
{
  g_autoptr (GError) error = NULL;

  g_message ("Connecting 1280x720 test monitor");
  test_monitor = meta_test_monitor_new (shell_global_get_context (shell_global_get ()),
                                        1280, 720, 60.0, &error);
  if (!test_monitor)
    g_critical ("Failed to connect a test monitor: %s", error->message);

  return G_SOURCE_REMOVE;
}

static void
on_monitors_changed (MetaMonitorManager *monitor_manager)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  if (meta_display_get_n_monitors (display) != 1)
    g_critical ("Expected a single monitor");

  shell_automation_event ("monitorsChanged");
  g_clear_signal_handler (&monitors_changed_id, monitor_manager);
}

G_MODULE_EXPORT void
nitronic_shell_test_init (void)
{
  ShellGlobal *global = shell_global_get ();
  MetaBackend *backend = shell_global_get_backend (global);
  MetaMonitorManager *monitor_manager = meta_backend_get_monitor_manager (backend);

  g_signal_connect (global, "shutdown", G_CALLBACK (on_shutdown), NULL);
  g_timeout_add_seconds_full (G_PRIORITY_LOW, 2, connect_monitor, NULL, NULL);
  shell_automation_define_event ("monitorsChanged", "Monitors changed");

  if (meta_display_get_n_monitors (shell_global_get_display (global)) != 0)
    g_critical ("Not running headless");

  monitors_changed_id = g_signal_connect (monitor_manager, "monitors-changed",
                                          G_CALLBACK (on_monitors_changed), NULL);
  shell_perf_log_set_enabled (shell_perf_log_get_default (), TRUE);
}

static void
on_overview_shown (void)
{
  shell_automation_event ("overviewShowDone");
}

static void
on_overview_hidden (void)
{
  shell_automation_event ("overviewHideDone");
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellOverview *overview = shell_overview_get_default ();

  shell_automation_define_event ("overviewShowDone", "Overview finished showing");
  shell_automation_define_event ("overviewHideDone", "Overview finished hiding");

  g_signal_connect (overview, "shown", G_CALLBACK (on_overview_shown), NULL);
  g_signal_connect (overview, "hidden", G_CALLBACK (on_overview_hidden), NULL);

  shell_overview_hide (overview);
  shell_automation_wait_leisure ();

  shell_overview_show (overview);
  shell_automation_wait_leisure ();

  return TRUE;
}

G_MODULE_EXPORT void
nitronic_shell_test_event (gint64        time,
                           const char   *name,
                           const GValue *arg)
{
  if (g_str_equal (name, "script.monitorsChanged"))
    monitors_changed = TRUE;
  else if (g_str_equal (name, "script.overviewHideDone"))
    overview_hidden = TRUE;
  else if (g_str_equal (name, "script.overviewShowDone"))
    overview_shown = TRUE;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_finish (GError **error)
{
  if (!monitors_changed)
    return test_fail (error, "Monitors never changed");
  if (!overview_hidden)
    return test_fail (error, "Failed to hide overview");
  if (!overview_shown)
    return test_fail (error, "Failed to show overview");
  return TRUE;
}
