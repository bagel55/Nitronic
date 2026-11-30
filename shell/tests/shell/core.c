/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Measures the most important (core) performance metrics of the shell: the
 * overview's latency and frame rate with various windows open, memory use
 * and the switch to the app grid. */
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
  { "overviewLatencyFirst", "Time to first frame after triggering overview, first time", "us" },
  { "overviewFpsFirst", "Frame rate when going to the overview, first time", "frames / s" },
  { "overviewLatencySubsequent", "Time to first frame after triggering overview, second time", "us" },
  { "overviewFpsSubsequent", "Frames rate when going to the overview, second time", "frames / s" },
  { "overviewFps5Windows", "Frames rate when going to the overview, 5 windows open", "frames / s" },
  { "overviewFps10Windows", "Frames rate when going to the overview, 10 windows open", "frames / s" },
  { "overviewFps5Maximized", "Frames rate when going to the overview, 5 maximized windows open", "frames / s" },
  { "overviewFps10Maximized", "Frames rate when going to the overview, 10 maximized windows open", "frames / s" },
  { "overviewFps5Alpha", "Frames rate when going to the overview, 5 alpha-transparent windows open", "frames / s" },
  { "overviewFps10Alpha", "Frames rate when going to the overview, 10 alpha-transparent windows open", "frames / s" },
  { "usedAfterOverview", "Malloc'ed bytes after the overview is shown once", "B" },
  { "leakedAfterOverview", "Additional malloc'ed bytes the second time the overview is shown", "B" },
  { "applicationsShowTimeFirst", "Time to switch to applications view, first time", "us" },
  { "applicationsShowTimeSubsequent", "Time to switch to applications view, second time", "us" },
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

typedef struct
{
  int width, height;
  gboolean alpha, maximized;
  int count;
  const char *metric;
} WindowConfig;

static const WindowConfig window_configs[] = {
  { 640, 480, FALSE, FALSE, 1, "overviewFpsSubsequent" },
  { 640, 480, FALSE, FALSE, 5, "overviewFps5Windows" },
  { 640, 480, FALSE, FALSE, 10, "overviewFps10Windows" },
  { 640, 480, FALSE, TRUE, 5, "overviewFps5Maximized" },
  { 640, 480, FALSE, TRUE, 10, "overviewFps10Maximized" },
  { 640, 480, TRUE, FALSE, 5, "overviewFps5Alpha" },
  { 640, 480, TRUE, FALSE, 10, "overviewFps10Alpha" },
};

static StButton *
get_show_apps_button (void)
{
  ShellOverviewControls *controls = shell_overview_get_controls (shell_overview_get_default ());

  return shell_dash_get_show_apps_button (SHELL_DASH (shell_overview_controls_get_dash (controls)));
}

static void
on_overview_shown (void)
{
  shell_automation_event ("overviewShowDone");
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellOverview *overview = shell_overview_get_default ();

  shell_automation_define_event ("overviewShowStart", "Starting to show the overview");
  shell_automation_define_event ("overviewShowDone", "Overview finished showing");
  shell_automation_define_event ("afterShowHide", "After a show/hide cycle for the overview");
  shell_automation_define_event ("applicationsShowStart", "Starting to switch to applications view");
  shell_automation_define_event ("applicationsShowDone", "Done switching to applications view");

  /* timestamps for the points in the frame cycle */
  shell_global_set_frame_timestamps (shell_global_get (), TRUE);

  g_signal_connect (overview, "shown", G_CALLBACK (on_overview_shown), NULL);

  shell_automation_sleep (1000);

  for (guint i = 0; i < 2 * G_N_ELEMENTS (window_configs); i++)
    {
      /* Twice to the overview for each configuration: the first time works
       * out the windows' mipmaps, the second gives clean numbers. */
      if (i % 2 == 0)
        {
          const WindowConfig *config = &window_configs[i / 2];

          shell_automation_destroy_test_windows ();
          for (int k = 0; k < config->count; k++)
            shell_automation_create_test_window (config->width, config->height,
                                                 config->alpha, config->maximized,
                                                 FALSE, FALSE);

          shell_automation_wait_test_windows ();
          shell_automation_sleep (1000);
          shell_automation_wait_leisure ();
        }

      shell_automation_event ("overviewShowStart");
      shell_overview_show (overview);

      shell_automation_wait_leisure ();
      shell_overview_hide (overview);
      shell_automation_wait_leisure ();

      shell_automation_sleep (1000);
      shell_automation_collect_statistics ();
      shell_automation_event ("afterShowHide");
    }

  shell_automation_destroy_test_windows ();
  shell_automation_sleep (1000);

  shell_overview_show (overview);
  shell_automation_wait_leisure ();

  for (int i = 0; i < 2; i++)
    {
      shell_automation_event ("applicationsShowStart");
      st_button_set_checked (get_show_apps_button (), TRUE);
      shell_automation_wait_leisure ();
      shell_automation_event ("applicationsShowDone");
      st_button_set_checked (get_show_apps_button (), FALSE);
      shell_automation_wait_leisure ();
    }

  return TRUE;
}

static gboolean showing_overview;
static gboolean finished_showing_overview;
static gint64 overview_show_start;
static int overview_frames;
static gint64 overview_latency;
static gint64 malloc_used_size;
static gint64 used_after_overview;
static int overview_show_count;
static gint64 applications_show_start;
static int applications_show_count;

static void
frame_done (gint64 time)
{
  if (showing_overview)
    {
      if (overview_frames == 0)
        overview_latency = time - overview_show_start;
      overview_frames++;
    }

  if (finished_showing_overview)
    {
      double dt, fps;

      showing_overview = FALSE;
      finished_showing_overview = FALSE;
      overview_show_count++;

      dt = (time - (overview_show_start + overview_latency)) / 1000000.0;
      /* a start frame and an end frame are one frame for the rate */
      fps = (overview_frames - 1) / dt;

      if (overview_show_count == 1)
        {
          set_metric ("overviewLatencyFirst", overview_latency);
          set_metric ("overviewFpsFirst", fps);
        }
      else if (overview_show_count == 2)
        {
          set_metric ("overviewLatencySubsequent", overview_latency);
        }

      /* other than overviewFpsFirst, the rate is from the second time each
       * window configuration is shown */
      if (overview_show_count % 2 == 0 &&
          overview_show_count / 2 <= (int) G_N_ELEMENTS (window_configs))
        set_metric (window_configs[overview_show_count / 2 - 1].metric, fps);
    }
}

G_MODULE_EXPORT void
nitronic_shell_test_event (gint64        time,
                           const char   *name,
                           const GValue *arg)
{
  if (g_str_equal (name, "script.overviewShowStart"))
    {
      showing_overview = TRUE;
      finished_showing_overview = FALSE;
      overview_show_start = time;
      overview_frames = 0;
    }
  else if (g_str_equal (name, "script.overviewShowDone"))
    {
      /* the state is set at the end of the zoom out; one more frame paints
       * before it counts as done */
      finished_showing_overview = TRUE;
    }
  else if (g_str_equal (name, "script.applicationsShowStart"))
    {
      applications_show_start = time;
    }
  else if (g_str_equal (name, "script.applicationsShowDone"))
    {
      applications_show_count++;
      set_metric (applications_show_count == 1 ? "applicationsShowTimeFirst"
                                               : "applicationsShowTimeSubsequent",
                  time - applications_show_start);
    }
  else if (g_str_equal (name, "script.afterShowHide"))
    {
      if (overview_show_count == 1)
        {
          used_after_overview = malloc_used_size;
          set_metric ("usedAfterOverview", malloc_used_size);
        }
      else
        {
          set_metric ("leakedAfterOverview", malloc_used_size - used_after_overview);
        }
    }
  else if (g_str_equal (name, "malloc.usedSize"))
    {
      if (arg && G_VALUE_HOLDS_INT (arg))
        malloc_used_size = g_value_get_int (arg);
    }
  else if (g_str_equal (name, "clutter.stagePaintDone"))
    {
      /* The end of drawing stands for when the user sees the frame. It leaves
       * out the GPU and the buffer swap, which doesn't upset the rate if
       * every frame takes as long; the latency comes out slightly low. */
      frame_done (time);
    }
}
