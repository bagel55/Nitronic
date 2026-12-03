/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests that the dash and the top bar reach the screen edges, so the pointer
 * pushed against an edge still hits them. */
#include "shell-dash.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-main.h"
#include "shell-overview.h"
#include "shell-perf-log.h"
#include "test-util.h"

#define EPSILON 0.1f

static gboolean fittsy_dash;
static gboolean fittsy_top_bar_vert;
static gboolean fittsy_top_bar_horz_ltr;
static gboolean fittsy_top_bar_horz_rtl;

static void
define_event (const char *name,
              const char *description)
{
  g_autofree char *full = g_strdup_printf ("script.%s", name);

  shell_perf_log_define_event (shell_perf_log_get_default (), full, description, "i");
}

static void
check_fittsiness (const char         *event,
                  ClutterActor       *actor,
                  ClutterOrientation  orientation,
                  float               edge)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  g_autofree char *full = g_strdup_printf ("script.%s", event);
  float x, y, px, py;
  ClutterActor *picked;

  clutter_actor_get_transformed_position (actor, &x, &y);
  if (orientation == CLUTTER_ORIENTATION_HORIZONTAL)
    {
      px = edge;
      py = y + floorf (clutter_actor_get_height (actor) / 2);
    }
  else
    {
      px = x + floorf (clutter_actor_get_width (actor) / 2);
      py = edge;
    }

  picked = clutter_stage_get_actor_at_pos (stage, CLUTTER_PICK_REACTIVE, px, py);
  shell_perf_log_event_i (shell_perf_log_get_default (), full, picked == actor);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellLayoutMonitor *primary =
    shell_layout_manager_get_primary_monitor (shell_layout_manager_get_default ());
  ShellOverviewControls *controls = shell_overview_get_controls (shell_overview_get_default ());
  ShellPanel *panel = shell_main_get_panel ();
  ClutterActor *show_apps, *activities;
  float top_edge, bottom_edge, left_edge, right_edge;

  define_event ("fittsyDash", "Dash extends to screen edge");
  define_event ("fittsyTopBarVert", "Top bar extends to top screen edge");
  define_event ("fittsyTopBarHorzLTR", "Top bar extends to left screen edge");
  define_event ("fittsyTopBarHorzRTL", "Top bar extends to right screen edge");

  top_edge = shell_layout_monitor_get_y (primary) + EPSILON;
  bottom_edge = shell_layout_monitor_get_y (primary) + shell_layout_monitor_get_height (primary) - EPSILON;
  left_edge = shell_layout_monitor_get_x (primary) + EPSILON;
  right_edge = shell_layout_monitor_get_x (primary) + shell_layout_monitor_get_width (primary) - EPSILON;

  shell_automation_wait_leisure ();

  show_apps = CLUTTER_ACTOR (shell_dash_get_show_apps_button (
    SHELL_DASH (shell_overview_controls_get_dash (controls))));
  g_debug ("Checking that dash extends to bottom screen edge");
  check_fittsiness ("fittsyDash", show_apps, CLUTTER_ORIENTATION_VERTICAL, bottom_edge);

  activities = shell_panel_get_indicator (panel, "activities");
  if (!activities)
    return test_fail (error, "No activities button");
  g_debug ("Checking that top bar extends to top screen edge");
  check_fittsiness ("fittsyTopBarVert", activities, CLUTTER_ORIENTATION_VERTICAL, top_edge);

  clutter_actor_set_text_direction (CLUTTER_ACTOR (panel), CLUTTER_TEXT_DIRECTION_LTR);
  shell_automation_wait_signal (shell_global_get_stage (shell_global_get ()), "after-update", 1000);

  g_debug ("Checking that top bar extends to left screen edge for LTR");
  check_fittsiness ("fittsyTopBarHorzLTR", activities, CLUTTER_ORIENTATION_HORIZONTAL, left_edge);

  clutter_actor_set_text_direction (CLUTTER_ACTOR (panel), CLUTTER_TEXT_DIRECTION_RTL);
  shell_automation_wait_signal (shell_global_get_stage (shell_global_get ()), "after-update", 1000);

  g_debug ("Checking that top bar extends to right screen edge for RTL");
  check_fittsiness ("fittsyTopBarHorzRTL", activities, CLUTTER_ORIENTATION_HORIZONTAL, right_edge);

  return TRUE;
}

G_MODULE_EXPORT void
nitronic_shell_test_event (gint64        time,
                           const char   *name,
                           const GValue *arg)
{
  gboolean value = arg && G_VALUE_HOLDS_INT (arg) && g_value_get_int (arg) != 0;

  if (g_str_equal (name, "script.fittsyDash"))
    fittsy_dash = value;
  else if (g_str_equal (name, "script.fittsyTopBarVert"))
    fittsy_top_bar_vert = value;
  else if (g_str_equal (name, "script.fittsyTopBarHorzLTR"))
    fittsy_top_bar_horz_ltr = value;
  else if (g_str_equal (name, "script.fittsyTopBarHorzRTL"))
    fittsy_top_bar_horz_rtl = value;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_finish (GError **error)
{
  if (!fittsy_dash)
    return test_fail (error, "Dash does not extend to screen edge");
  if (!fittsy_top_bar_vert)
    return test_fail (error, "Top bar does not extend to top screen edge");
  if (!fittsy_top_bar_horz_ltr)
    return test_fail (error, "Top bar does not extend to left screen edge");
  if (!fittsy_top_bar_horz_rtl)
    return test_fail (error, "Top bar does not extend to right screen edge");
  return TRUE;
}
