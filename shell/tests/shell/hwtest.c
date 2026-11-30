/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Hardware performance test: time to desktop, overview and app grid, redraw
 * times and an application's start time. Needs gedit installed. */
#include <json-glib/json-glib.h>
#include <meta/display.h>
#include <meta/window.h>

#include "shell-app-system.h"
#include "shell-dash.h"
#include "shell-global.h"
#include "shell-overview.h"
#include "test-util.h"

typedef struct
{
  const char *name;
  const char *description;
  const char *units;
} MetricInfo;

static const MetricInfo metric_infos[] = {
  { "timeToDesktop", "Time from starting graphical.target to desktop showing", "us" },
  { "overviewShowTime", "Time to switch to overview view, first time", "us" },
  { "applicationsShowTime", "Time to switch to applications view, first time", "us" },
  { "mainViewRedrawTime", "Time to redraw the main view, full screen", "us" },
  { "overviewRedrawTime", "Time to redraw the overview, full screen, 5 windows", "us" },
  { "applicationRedrawTime", "Time to redraw frame with a maximized application update", "us" },
  { "geditStartTime", "Time from gedit launch to window drawn", "us" },
};

static void
set_metric (const char *name,
            double      value)
{
  for (guint i = 0; i < G_N_ELEMENTS (metric_infos); i++)
    {
      if (g_str_equal (metric_infos[i].name, name))
        {
          shell_automation_set_metric (name, metric_infos[i].description,
                                       metric_infos[i].units, value);
          return;
        }
    }
  g_assert_not_reached ();
}

static StButton *
get_show_apps_button (void)
{
  ShellOverviewControls *controls = shell_overview_get_controls (shell_overview_get_default ());

  return shell_dash_get_show_apps_button (SHELL_DASH (shell_overview_controls_get_dash (controls)));
}

static void
queue_redraw (void)
{
  clutter_actor_queue_redraw (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));
}

/* Redraws the stage on every frame for @milliseconds. GNOME's version
 * returned at once, so its redraw times came from no redraws. */
static void
wait_and_draw (guint milliseconds)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  g_autoptr (ClutterTimeline) timeline = clutter_timeline_new_for_actor (stage, milliseconds);

  g_signal_connect_swapped (timeline, "new-frame", G_CALLBACK (queue_redraw), NULL);
  clutter_timeline_start (timeline);
  shell_automation_wait_signal (timeline, "completed", 0);
  clutter_timeline_stop (timeline);
}

static gint64
extract_boot_timestamp (void)
{
  const char *argv[] = {
    "journalctl", "-b", "MESSAGE_ID=7d4958e842da4a758f6c1cdc7b36dcc5",
    "UNIT=graphical.target", "-o", "json", NULL,
  };
  g_autoptr (GSubprocess) process = NULL;
  g_autoptr (GDataInputStream) stream = NULL;
  gint64 result = 0;
  char *line;

  process = g_subprocess_newv (argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE, NULL);
  if (!process)
    return 0;

  stream = g_data_input_stream_new (g_subprocess_get_stdout_pipe (process));
  while ((line = g_data_input_stream_read_line_utf8 (stream, NULL, NULL, NULL)))
    {
      g_autoptr (JsonParser) parser = json_parser_new ();
      JsonNode *root;

      if (json_parser_load_from_data (parser, line, -1, NULL) &&
          (root = json_parser_get_root (parser)) && JSON_NODE_HOLDS_OBJECT (root))
        {
          const char *timestamp =
            json_object_get_string_member_with_default (json_node_get_object (root),
                                                        "__MONOTONIC_TIMESTAMP", NULL);

          if (timestamp)
            result = g_ascii_strtoll (timestamp, NULL, 10);
        }
      g_free (line);
    }

  return result;
}

static gboolean
app_has_windows (gpointer user_data)
{
  GSList *windows = shell_app_get_windows (user_data);

  return windows != NULL;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ShellOverview *overview = shell_overview_get_default ();
  g_autoptr (GSettings) interface_settings = NULL;
  ShellApp *app;
  MetaWindow *window;
  ClutterActor *actor;

  shell_automation_define_event ("desktopShown", "Finished initial animation");
  shell_automation_define_event ("overviewShowStart", "Starting to show the overview");
  shell_automation_define_event ("overviewShowDone", "Overview finished showing");
  shell_automation_define_event ("applicationsShowStart", "Starting to switch to applications view");
  shell_automation_define_event ("applicationsShowDone", "Done switching to applications view");
  shell_automation_define_event ("mainViewDrawStart", "Drawing main view");
  shell_automation_define_event ("mainViewDrawDone", "Ending timing main view drawing");
  shell_automation_define_event ("overviewDrawStart", "Drawing overview");
  shell_automation_define_event ("overviewDrawDone", "Ending timing overview drawing");
  shell_automation_define_event ("redrawTestStart", "Drawing application window");
  shell_automation_define_event ("redrawTestDone", "Ending timing application window drawing");
  shell_automation_define_event ("collectTimings", "Accumulate frame timings from redraw tests");
  shell_automation_define_event ("geditLaunch", "gedit application launch");
  shell_automation_define_event ("geditFirstFrame", "first frame of gedit window drawn");

  shell_automation_wait_leisure ();
  shell_automation_event ("desktopShown");

  interface_settings = g_settings_new ("org.gnome.desktop.interface");
  g_settings_set_boolean (interface_settings, "enable-animations", FALSE);

  shell_automation_event ("overviewShowStart");
  shell_overview_show (overview);
  shell_automation_wait_leisure ();
  shell_automation_event ("overviewShowDone");

  shell_automation_sleep (1000);

  shell_automation_event ("applicationsShowStart");
  st_button_set_checked (get_show_apps_button (), TRUE);
  shell_automation_wait_leisure ();
  shell_automation_event ("applicationsShowDone");

  shell_automation_sleep (1000);

  shell_overview_hide (overview);
  shell_automation_wait_leisure ();

  /* redraw speed */
  shell_global_set_frame_timestamps (global, TRUE);
  shell_global_set_frame_finish_timestamp (global, TRUE);

  for (int k = 0; k < 5; k++)
    shell_automation_create_test_window (640, 480, FALSE, TRUE, FALSE, FALSE);
  shell_automation_wait_test_windows ();

  shell_automation_sleep (1000);

  shell_automation_event ("mainViewDrawStart");
  wait_and_draw (1000);
  shell_automation_event ("mainViewDrawDone");

  shell_overview_show (overview);
  shell_automation_wait_leisure ();

  shell_automation_sleep (1500);

  shell_automation_event ("overviewDrawStart");
  wait_and_draw (1000);
  shell_automation_event ("overviewDrawDone");

  shell_automation_destroy_test_windows ();
  shell_overview_hide (overview);

  shell_automation_create_test_window (640, 480, FALSE, TRUE, TRUE, FALSE);
  shell_automation_wait_test_windows ();

  shell_automation_sleep (1000);

  shell_automation_event ("redrawTestStart");
  shell_automation_sleep (1000);
  shell_automation_event ("redrawTestDone");

  shell_automation_sleep (1000);
  shell_automation_event ("collectTimings");

  shell_automation_destroy_test_windows ();

  shell_global_set_frame_timestamps (global, FALSE);
  shell_global_set_frame_finish_timestamp (global, FALSE);

  shell_automation_sleep (1000);

  app = shell_app_system_lookup_app (shell_app_system_get_default (), "org.gnome.gedit.desktop");
  if (!app)
    return test_fail (error, "gedit is not installed");

  if (shell_app_get_windows (app))
    return test_fail (error, "gedit was already running");

  shell_automation_event ("geditLaunch");
  shell_app_activate (app);

  shell_automation_wait_for (app_has_windows, app, 0);

  window = shell_app_get_windows (app)->data;
  actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  shell_automation_wait_signal (actor, "first-frame", 0);
  shell_automation_event ("geditFirstFrame");

  shell_automation_sleep (1000);

  meta_window_delete (window, shell_global_get_current_time (global));

  shell_automation_sleep (1000);

  g_settings_set_boolean (interface_settings, "enable-animations", TRUE);
  return TRUE;
}

static gint64 overview_show_start;
static gint64 applications_show_start;
static gint64 stage_paint_start = -1;
static const char *redraw_timing;
static GHashTable *redraw_times; /* timing name -> GArray of gint64 */
static gint64 gedit_launch_time;

static int
compare_times (gconstpointer a,
               gconstpointer b)
{
  gint64 ta = *(const gint64 *) a, tb = *(const gint64 *) b;

  return ta < tb ? -1 : ta > tb;
}

static void
collect_timings (void)
{
  GHashTableIter iter;
  gpointer key, value;

  if (!redraw_times)
    return;

  g_hash_table_iter_init (&iter, redraw_times);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      GArray *times = value;
      g_autofree char *metric = g_strdup_printf ("%sRedrawTime", (const char *) key);
      double median;

      g_array_sort (times, compare_times);
      if (times->len == 0)
        median = -1;
      else if (times->len % 2 == 1)
        median = g_array_index (times, gint64, (times->len - 1) / 2);
      else
        median = round ((g_array_index (times, gint64, times->len / 2 - 1) +
                         g_array_index (times, gint64, times->len / 2)) / 2.0);

      set_metric (metric, median);
    }
}

G_MODULE_EXPORT void
nitronic_shell_test_event (gint64        time,
                           const char   *name,
                           const GValue *arg)
{
  if (g_str_equal (name, "script.desktopShown"))
    set_metric ("timeToDesktop", time - extract_boot_timestamp ());
  else if (g_str_equal (name, "script.overviewShowStart"))
    overview_show_start = time;
  else if (g_str_equal (name, "script.overviewShowDone"))
    set_metric ("overviewShowTime", time - overview_show_start);
  else if (g_str_equal (name, "script.applicationsShowStart"))
    applications_show_start = time;
  else if (g_str_equal (name, "script.applicationsShowDone"))
    set_metric ("applicationsShowTime", time - applications_show_start);
  else if (g_str_equal (name, "script.mainViewDrawStart"))
    redraw_timing = "mainView";
  else if (g_str_equal (name, "script.overviewDrawStart"))
    redraw_timing = "overview";
  else if (g_str_equal (name, "script.redrawTestStart"))
    redraw_timing = "application";
  else if (g_str_equal (name, "script.mainViewDrawDone") ||
           g_str_equal (name, "script.overviewDrawDone") ||
           g_str_equal (name, "script.redrawTestDone"))
    redraw_timing = NULL;
  else if (g_str_equal (name, "script.collectTimings"))
    collect_timings ();
  else if (g_str_equal (name, "script.geditLaunch"))
    gedit_launch_time = time;
  else if (g_str_equal (name, "script.geditFirstFrame"))
    set_metric ("geditStartTime", time - gedit_launch_time);
  else if (g_str_equal (name, "clutter.stagePaintStart"))
    stage_paint_start = time;
  else if (g_str_equal (name, "clutter.paintCompletedTimestamp"))
    {
      if (redraw_timing && stage_paint_start >= 0)
        {
          GArray *times;
          gint64 elapsed = time - stage_paint_start;

          if (!redraw_times)
            redraw_times = g_hash_table_new_full (g_str_hash, g_str_equal, NULL,
                                                  (GDestroyNotify) g_array_unref);
          times = g_hash_table_lookup (redraw_times, redraw_timing);
          if (!times)
            {
              times = g_array_new (FALSE, FALSE, sizeof (gint64));
              g_hash_table_insert (redraw_times, (gpointer) redraw_timing, times);
            }
          g_array_append_val (times, elapsed);
        }
      stage_paint_start = -1;
    }
}
