/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests the layout with a second monitor. */
#include <meta/display.h>
#include <meta-test/meta-test-monitor.h>

#include "shell-global.h"
#include "shell-layout-manager.h"
#include "test-util.h"

static MetaTestMonitor *test_monitor;

static void
on_shutdown (void)
{
  g_clear_pointer (&test_monitor, meta_test_monitor_destroy);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellLayoutManager *layout_manager = shell_layout_manager_get_default ();
  g_autoptr (GError) local_error = NULL;

  g_signal_connect (shell_global_get (), "shutdown", G_CALLBACK (on_shutdown), NULL);

  test_monitor = meta_test_monitor_new (shell_global_get_context (shell_global_get ()),
                                        1280, 720, 60.0, &local_error);
  if (!test_monitor)
    return test_fail (error, "Failed to add a test monitor: %s", local_error->message);

  shell_automation_wait_signal (layout_manager, "monitors-changed", 0);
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
