/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests that the UI groups follow the stage size as monitors come and go. */
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta-test/meta-test-monitor.h>

#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-overview.h"
#include "test-util.h"

static gboolean
check_allocation (ClutterActor  *actor,
                  GError       **error)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  float stage_width = clutter_actor_get_width (CLUTTER_ACTOR (stage));
  float stage_height = clutter_actor_get_height (CLUTTER_ACTOR (stage));
  ClutterActorBox box;

  clutter_actor_get_allocation_box (actor, &box);
  if (clutter_actor_box_get_width (&box) != stage_width ||
      clutter_actor_box_get_height (&box) != stage_height)
    return test_fail (error, "%s allocation is %gx%g, expected %gx%g",
                      clutter_actor_get_name (actor),
                      clutter_actor_box_get_width (&box), clutter_actor_box_get_height (&box),
                      stage_width, stage_height);
  return TRUE;
}

static gboolean
check_groups (GError **error)
{
  ShellLayoutManager *layout_manager = shell_layout_manager_get_default ();

  return check_allocation (shell_layout_manager_get_ui_group (layout_manager), error) &&
         check_allocation (shell_layout_manager_get_overview_group (layout_manager), error);
}

typedef void (*MonitorChange) (MetaTestMonitor **monitor);

static void
add_monitor (MetaTestMonitor **monitor)
{
  g_autoptr (GError) error = NULL;

  *monitor = meta_test_monitor_new (shell_global_get_context (shell_global_get ()),
                                    1920, 1080, 60.0, &error);
  if (!*monitor)
    g_critical ("Failed to add a test monitor: %s", error->message);
}

static void
remove_monitor (MetaTestMonitor **monitor)
{
  g_clear_pointer (monitor, meta_test_monitor_destroy);
}

static void
on_monitors_changed (gpointer user_data)
{
  *(gboolean *) user_data = TRUE;
}

static gboolean
is_set (gpointer user_data)
{
  return *(gboolean *) user_data;
}

static void
change_monitors (MonitorChange     change,
                 MetaTestMonitor **monitor)
{
  ShellOverview *overview = shell_overview_get_default ();
  MetaMonitorManager *manager =
    meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));
  gboolean changed = FALSE;
  gulong id;

  shell_overview_hide (overview);
  shell_automation_wait_leisure ();

  id = g_signal_connect_swapped (manager, "monitors-changed",
                                 G_CALLBACK (on_monitors_changed), &changed);
  change (monitor);
  shell_automation_wait_for (is_set, &changed, 0);
  g_signal_handler_disconnect (manager, id);

  shell_automation_wait_leisure ();
  shell_overview_show (overview);
  shell_automation_wait_leisure ();
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  MetaTestMonitor *monitor = NULL;
  gboolean ok;

  shell_overview_show (shell_overview_get_default ());
  shell_automation_wait_leisure ();
  if (!check_groups (error))
    return FALSE;

  change_monitors (add_monitor, &monitor);
  ok = check_groups (error);

  if (ok)
    {
      change_monitors (remove_monitor, &monitor);
      ok = check_groups (error);
    }

  g_clear_pointer (&monitor, meta_test_monitor_destroy);
  return ok;
}
