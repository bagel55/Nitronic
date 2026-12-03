/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests the layout across two monitors (the shell starts with a second
 * --virtual-monitor; automation-modules gives it). */
#include <meta/display.h>

#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-overview.h"
#include "test-util.h"

static gboolean
check_allocation (ClutterActor  *actor,
                  GError       **error)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterActorBox box;

  clutter_actor_get_allocation_box (actor, &box);
  if (clutter_actor_box_get_width (&box) != clutter_actor_get_width (stage) ||
      clutter_actor_box_get_height (&box) != clutter_actor_get_height (stage))
    return test_fail (error, "%s allocation is %gx%g, expected the stage's %gx%g",
                      clutter_actor_get_name (actor),
                      clutter_actor_box_get_width (&box), clutter_actor_box_get_height (&box),
                      clutter_actor_get_width (stage), clutter_actor_get_height (stage));
  return TRUE;
}

/* The UI and overview groups span both monitors, in and out of the overview. */
G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellLayoutManager *layout_manager = shell_layout_manager_get_default ();
  ShellOverview *overview = shell_overview_get_default ();

  for (int i = 0; i < 2; i++)
    {
      if (i == 0)
        shell_overview_show (overview);
      else
        shell_overview_hide (overview);
      shell_automation_wait_leisure ();

      if (!check_allocation (shell_layout_manager_get_ui_group (layout_manager), error) ||
          !check_allocation (shell_layout_manager_get_overview_group (layout_manager), error))
        return FALSE;
    }
  return TRUE;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_finish (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (global));
  ShellLayoutManager *layout_manager = shell_layout_manager_get_default ();
  int n_monitors = meta_display_get_n_monitors (display);
  int expected_width = 0, expected_height = 0;

  test_expect_equal (error, n_monitors, 2, "Configured monitors");

  for (int i = 0; i < n_monitors; i++)
    {
      MtkRectangle geometry;

      meta_display_get_monitor_geometry (display, i, &geometry);
      expected_width += geometry.width;
      expected_height = MAX (expected_height, geometry.height);
    }
  g_message ("Expecting screen to have size of: %dx%d", expected_width, expected_height);

  test_expect_equal (error, shell_global_get_screen_width (global), expected_width, "Screen Width");
  test_expect_equal (error, shell_global_get_screen_height (global), expected_height, "Screen Height");

  test_expect_equal (error, (int) clutter_actor_get_width (stage),
                     shell_global_get_screen_width (global), "Stage Width");
  test_expect_equal (error, (int) clutter_actor_get_height (stage),
                     shell_global_get_screen_height (global), "Stage Height");

  test_expect_equal (error, shell_layout_manager_get_n_monitors (layout_manager), n_monitors,
                     "Monitors length");
  if (shell_layout_manager_get_primary_monitor (layout_manager) !=
      shell_layout_manager_get_monitor (layout_manager, 0))
    return test_fail (error, "Primary Monitor is not monitor 0");
  test_expect_equal (error, shell_layout_manager_get_n_backgrounds (layout_manager), n_monitors,
                     "Background Managers length");

  for (int i = 0; i < n_monitors; i++)
    {
      ShellLayoutMonitor *monitor = shell_layout_manager_get_monitor (layout_manager, i);
      MtkRectangle geometry;
      char desc[64];

      meta_display_get_monitor_geometry (display, i, &geometry);

      g_snprintf (desc, sizeof desc, "Monitor %d index", i);
      test_expect_equal (error, shell_layout_monitor_get_index (monitor), i, desc);
      g_snprintf (desc, sizeof desc, "Monitor %d x", i);
      test_expect_equal (error, shell_layout_monitor_get_x (monitor), geometry.x, desc);
      g_snprintf (desc, sizeof desc, "Monitor %d y", i);
      test_expect_equal (error, shell_layout_monitor_get_y (monitor), geometry.y, desc);
      g_snprintf (desc, sizeof desc, "Monitor %d width", i);
      test_expect_equal (error, shell_layout_monitor_get_width (monitor), geometry.width, desc);
      g_snprintf (desc, sizeof desc, "Monitor %d height", i);
      test_expect_equal (error, shell_layout_monitor_get_height (monitor), geometry.height, desc);
    }

  return TRUE;
}
