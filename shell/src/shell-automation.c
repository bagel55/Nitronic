/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Test modules: loads the module given with --automation-module, runs it once
 * the shell has started, with a helper process that opens test windows, then
 * replays the performance log through it, writes the metrics and exits.
 * Replaces js/ui/scripting.js.
 */

#include "config.h"

#include <gmodule.h>
#include <math.h>
#include <json-glib/json-glib.h>
#include <meta/main.h>
#include <meta/meta-context.h>
#include <meta/meta-shaped-texture.h>
#include <meta/meta-window-actor.h>
#include <meta/window.h>

#include "shell-automation-private.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-perf-log.h"
#include "shell-util.h"

#define PERF_HELPER_NAME "io.github.bagel55.Nitronic.Shell.PerfHelper"
#define PERF_HELPER_PATH "/io/github/bagel55/Nitronic/Shell/PerfHelper"
#define PERF_HELPER_IFACE "io.github.bagel55.Nitronic.Shell.PerfHelper"

typedef struct
{
  char *name;
  char *description;
  char *units;
  double value;
} Metric;

typedef struct
{
  GModule *module;
  ShellTestInitFunc init;
  ShellTestRunFunc run;
  ShellTestEventFunc event;
  ShellTestFinishFunc finish;

  gboolean helper_auto_exit;
  guint helper_watch_id;
  gboolean started;

  GPtrArray *metrics;

  /* Test windows asked for that the compositor hasn't created yet, and
   * the ones it created that haven't drawn their first frame */
  guint windows_pending;
  gulong window_created_id;
  GPtrArray *windows_undrawn;
} Automation;

static Automation automation;

static void
metric_free (Metric *metric)
{
  g_free (metric->name);
  g_free (metric->description);
  g_free (metric->units);
  g_free (metric);
}

static void
set_flag (gpointer user_data)
{
  *(gboolean *) user_data = TRUE;
}

/**
 * shell_automation_sleep:
 * @milliseconds: how long
 *
 * Lets the shell run for @milliseconds.
 */
void
shell_automation_sleep (guint milliseconds)
{
  gboolean done = FALSE;

  g_source_set_name_by_id (g_timeout_add_once (milliseconds, set_flag, &done),
                           "[nitronic-shell] automation sleep");
  while (!done)
    g_main_context_iteration (NULL, TRUE);
}

/**
 * shell_automation_wait_leisure:
 *
 * Lets the shell run until it is idle: no animations and nothing else
 * marked as work (see shell_global_begin_work()).
 */
void
shell_automation_wait_leisure (void)
{
  gboolean done = FALSE;

  shell_global_run_at_leisure (shell_global_get (), set_flag, &done, NULL);
  while (!done)
    g_main_context_iteration (NULL, TRUE);
}

/**
 * shell_automation_wait_for:
 * @condition: (scope call): checked after each main loop iteration
 * @user_data: data for @condition
 * @timeout_ms: how long to wait at most, 0 for no limit
 *
 * Lets the shell run until @condition holds.
 *
 * Returns: whether @condition held before the timeout
 */
gboolean
shell_automation_wait_for (ShellAutomationCondition condition,
                           gpointer                 user_data,
                           guint                    timeout_ms)
{
  gboolean timed_out = FALSE;
  guint id = 0;

  if (timeout_ms)
    {
      id = g_timeout_add_once (timeout_ms, set_flag, &timed_out);
      g_source_set_name_by_id (id, "[nitronic-shell] automation wait timeout");
    }

  while (!condition (user_data))
    {
      if (timed_out)
        return FALSE;
      g_main_context_iteration (NULL, TRUE);
    }

  if (!timed_out)
    g_clear_handle_id (&id, g_source_remove);
  return TRUE;
}

static gboolean
is_set (gpointer user_data)
{
  return *(gboolean *) user_data;
}

/**
 * shell_automation_wait_signal:
 * @instance: (type GObject.Object): the object
 * @detailed_signal: the signal
 * @timeout_ms: how long to wait at most, 0 for no limit
 *
 * Lets the shell run until @instance emits @detailed_signal. The handler
 * returns nothing, so this is for signals without a return value.
 *
 * Returns: whether the signal came before the timeout
 */
gboolean
shell_automation_wait_signal (gpointer    instance,
                              const char *detailed_signal,
                              guint       timeout_ms)
{
  gboolean emitted = FALSE;
  gboolean ret;
  gulong id;

  id = g_signal_connect_swapped (instance, detailed_signal, G_CALLBACK (set_flag), &emitted);
  ret = shell_automation_wait_for (is_set, &emitted, timeout_ms);
  g_signal_handler_disconnect (instance, id);

  return ret;
}

/* Perf helper */

typedef struct
{
  gboolean done;
  GVariant *reply;
  GError *error;
} CallData;

static void
on_helper_reply (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  CallData *data = user_data;

  data->reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &data->error);
  data->done = TRUE;
}

static void
on_helper_reply_ignored (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (!reply)
    g_warning ("Automation: perf helper call failed: %s", error->message);
}

/* The helper is a Wayland client: the shell has to keep running while it
 * answers. */
static void
call_helper (const char *method,
             GVariant   *parameters,
             gboolean    wait)
{
  GDBusConnection *bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  CallData data = { 0 };

  if (!bus)
    return;

  if (!wait)
    {
      g_dbus_connection_call (bus, PERF_HELPER_NAME, PERF_HELPER_PATH, PERF_HELPER_IFACE,
                              method, parameters, NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                              NULL, on_helper_reply_ignored, NULL);
      g_object_unref (bus);
      return;
    }

  g_dbus_connection_call (bus, PERF_HELPER_NAME, PERF_HELPER_PATH, PERF_HELPER_IFACE,
                          method, parameters, NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                          NULL, on_helper_reply, &data);
  while (!data.done)
    g_main_context_iteration (NULL, TRUE);

  if (data.error)
    {
      g_warning ("Automation: perf helper call %s failed: %s", method, data.error->message);
      g_error_free (data.error);
    }
  g_clear_pointer (&data.reply, g_variant_unref);
  g_object_unref (bus);
}

static void
forget_undrawn (MetaWindow *window)
{
  g_signal_handlers_disconnect_by_func (window, forget_undrawn, NULL);
  g_ptr_array_remove_fast (automation.windows_undrawn, window);
}

static void
on_window_created (MetaDisplay *display,
                   MetaWindow  *window,
                   gpointer     data)
{
  if (automation.windows_pending == 0)
    return;
  automation.windows_pending--;
  g_ptr_array_add (automation.windows_undrawn, window);
  g_signal_connect (window, "unmanaged", G_CALLBACK (forget_undrawn), NULL);
}

static void
expect_test_window (void)
{
  if (!automation.window_created_id)
    {
      automation.windows_undrawn = g_ptr_array_new ();
      automation.window_created_id =
        g_signal_connect (shell_global_get_display (shell_global_get ()), "window-created",
                          G_CALLBACK (on_window_created), NULL);
    }
  automation.windows_pending++;
}

/**
 * shell_automation_create_test_window:
 * @width: width
 * @height: height
 * @alpha: whether the window has an alpha channel
 * @maximized: whether it starts maximized
 * @redraws: whether it keeps redrawing
 * @text_input: whether it takes text input
 *
 * Has the helper open a test window; shell_automation_wait_test_windows()
 * waits until it is shown.
 */
void
shell_automation_create_test_window (int      width,
                                     int      height,
                                     gboolean alpha,
                                     gboolean maximized,
                                     gboolean redraws,
                                     gboolean text_input)
{
  expect_test_window ();
  call_helper ("CreateWindow",
               g_variant_new ("(iibbbb)", width, height, alpha, maximized, redraws, text_input),
               FALSE);
}

/**
 * shell_automation_create_test_child_window:
 * @width: width
 * @height: height
 * @modal: whether it is a modal dialog, which the shell attaches
 *
 * Has the helper open a child window of its first window.
 */
void
shell_automation_create_test_child_window (int      width,
                                           int      height,
                                           gboolean modal)
{
  expect_test_window ();
  call_helper ("CreateChildWindow", g_variant_new ("(iib)", width, height, modal), FALSE);
}

/* Every window asked for exists, has a size and has its first frame
 * committed: the helper reports a window shown at its first GTK snapshot,
 * which can come before the compositor has the window at all, and before
 * its first frame is rendered and committed, which takes seconds on
 * llvmpipe. Only new windows count, and only shown ones: a test may have
 * minimized a window or its parent. */
static gboolean
windows_drawn (gpointer data)
{
  if (automation.windows_pending > 0)
    return FALSE;

  for (guint i = automation.windows_undrawn->len; i-- > 0;)
    {
      MetaWindow *window = g_ptr_array_index (automation.windows_undrawn, i);
      MetaWindowActor *actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (window));
      MetaShapedTexture *texture;
      MtkRectangle frame;

      /* Minimized, or a child of a minimized window: nothing is drawn */
      if (!meta_window_showing_on_its_workspace (window))
        continue;
      meta_window_get_frame_rect (window, &frame);
      if (!actor || frame.width <= 0 || frame.height <= 0)
        return FALSE;
      /* An X11 window has no surface until Xwayland associates one */
      texture = meta_window_actor_get_texture (actor);
      if (!texture || !meta_shaped_texture_get_texture (texture))
        return FALSE;
      forget_undrawn (window);
    }
  return TRUE;
}

/**
 * shell_automation_wait_test_windows:
 *
 * Lets the shell run until the helper's windows are shown and drawn: each
 * has a size and its first frame committed (at most 10 s).
 */
void
shell_automation_wait_test_windows (void)
{
  call_helper ("WaitWindows", NULL, TRUE);
  if (automation.window_created_id &&
      !shell_automation_wait_for (windows_drawn, NULL, 10000))
    g_warning ("Automation: a test window wasn't drawn within 10 s (%u not created)",
               automation.windows_pending);
}

/**
 * shell_automation_destroy_test_windows:
 *
 * Closes the helper's windows.
 */
void
shell_automation_destroy_test_windows (void)
{
  automation.windows_pending = 0;
  while (automation.windows_undrawn && automation.windows_undrawn->len > 0)
    forget_undrawn (g_ptr_array_index (automation.windows_undrawn, 0));
  call_helper ("DestroyWindows", NULL, TRUE);
}

/**
 * shell_automation_disable_helper_auto_exit:
 *
 * Keeps the helper, and its windows, until the shell exits.
 */
void
shell_automation_disable_helper_auto_exit (void)
{
  automation.helper_auto_exit = FALSE;
}

/* Events and metrics */

/**
 * shell_automation_define_event:
 * @name: the event, without the `script.` prefix
 * @description: what it means
 *
 * Defines a performance log event for the test.
 */
void
shell_automation_define_event (const char *name,
                               const char *description)
{
  g_autofree char *full = g_strdup_printf ("script.%s", name);

  shell_perf_log_define_event (shell_perf_log_get_default (), full, description, "");
}

/**
 * shell_automation_event:
 * @name: the event, without the `script.` prefix
 *
 * Logs a performance log event defined with shell_automation_define_event().
 */
void
shell_automation_event (const char *name)
{
  g_autofree char *full = g_strdup_printf ("script.%s", name);

  shell_perf_log_event (shell_perf_log_get_default (), full);
}

/**
 * shell_automation_collect_statistics:
 *
 * Collects the performance statistics now.
 */
void
shell_automation_collect_statistics (void)
{
  shell_perf_log_collect_statistics (shell_perf_log_get_default ());
}

/**
 * shell_automation_set_metric:
 * @name: the metric
 * @description: what it measures
 * @units: its units
 * @value: its value
 *
 * Reports a metric of the test.
 */
void
shell_automation_set_metric (const char *name,
                             const char *description,
                             const char *units,
                             double      value)
{
  Metric *metric;

  for (guint i = 0; i < automation.metrics->len; i++)
    {
      metric = g_ptr_array_index (automation.metrics, i);
      if (g_str_equal (metric->name, name))
        {
          metric->value = value;
          return;
        }
    }

  metric = g_new0 (Metric, 1);
  metric->name = g_strdup (name);
  metric->description = g_strdup (description);
  metric->units = g_strdup (units);
  metric->value = value;
  g_ptr_array_add (automation.metrics, metric);
}

/* Running */

gboolean
_shell_automation_load (GFile   *module_file,
                        GError **error)
{
  g_autofree char *path = g_file_get_path (module_file);
  gpointer symbol;

  automation.module = g_module_open (path, G_MODULE_BIND_LOCAL);
  if (!automation.module)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to load the test module: %s", g_module_error ());
      return FALSE;
    }

  if (!g_module_symbol (automation.module, "nitronic_shell_test_run", &symbol))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "The test module %s has no nitronic_shell_test_run()", path);
      g_clear_pointer (&automation.module, g_module_close);
      return FALSE;
    }
  automation.run = symbol;

  if (g_module_symbol (automation.module, "nitronic_shell_test_init", &symbol))
    automation.init = symbol;
  if (g_module_symbol (automation.module, "nitronic_shell_test_event", &symbol))
    automation.event = symbol;
  if (g_module_symbol (automation.module, "nitronic_shell_test_finish", &symbol))
    automation.finish = symbol;

  automation.helper_auto_exit = TRUE;
  automation.metrics = g_ptr_array_new_with_free_func ((GDestroyNotify) metric_free);
  return TRUE;
}

gboolean
_shell_automation_active (void)
{
  return automation.module != NULL;
}

void
_shell_automation_init (void)
{
  if (automation.init)
    automation.init ();
}

static void
replay_event (gint64      time,
              const char *name,
              const char *signature,
              GValue     *arg,
              gpointer    user_data)
{
  automation.event (time, name, arg);
}

static void
write_string (GOutputStream *out,
              const char    *string)
{
  shell_write_string_to_stream (out, string, NULL);
}

static void
write_json_string (GOutputStream *out,
                   const char    *string)
{
  g_autoptr (JsonNode) node = json_node_init_string (json_node_alloc (), string);
  g_autofree char *text = json_to_string (node, FALSE);

  write_string (out, text);
}

static gboolean
write_output (const char  *output_file,
              GError     **error)
{
  ShellPerfLog *perf_log = shell_perf_log_get_default ();
  ShellLayoutManager *layout_manager = shell_layout_manager_get_default ();
  g_autoptr (GFile) file = g_file_new_for_path (output_file);
  g_autoptr (GFileOutputStream) raw = NULL;
  g_autoptr (GOutputStream) out = NULL;
  int primary = shell_layout_manager_get_primary_index (layout_manager);

  raw = g_file_replace (file, NULL, FALSE, G_FILE_CREATE_NONE, NULL, error);
  if (!raw)
    return FALSE;
  out = g_buffered_output_stream_new_sized (G_OUTPUT_STREAM (raw), 4096);

  write_string (out, "{\n");
  write_string (out, "\"events\":\n");
  shell_perf_log_dump_events (perf_log, out, NULL);

  write_string (out, ",\n\"monitors\":\n[");
  for (int i = 0; i < shell_layout_manager_get_n_monitors (layout_manager); i++)
    {
      ShellLayoutMonitor *monitor = shell_layout_manager_get_monitor (layout_manager, i);
      g_autofree char *text =
        g_strdup_printf ("%s\"%s%dx%d+%d+%d\"", i ? ", " : "", i == primary ? "*" : "",
                         shell_layout_monitor_get_width (monitor),
                         shell_layout_monitor_get_height (monitor),
                         shell_layout_monitor_get_x (monitor),
                         shell_layout_monitor_get_y (monitor));

      write_string (out, text);
    }
  write_string (out, " ]");

  write_string (out, ",\n\"metrics\":\n[ ");
  for (guint i = 0; i < automation.metrics->len; i++)
    {
      Metric *metric = g_ptr_array_index (automation.metrics, i);
      char value[G_ASCII_DTOSTR_BUF_SIZE];

      if (i)
        write_string (out, ",\n  ");
      write_string (out, "{ \"name\": ");
      write_json_string (out, metric->name);
      write_string (out, ",\n    \"description\": ");
      write_json_string (out, metric->description);
      write_string (out, ",\n    \"units\": ");
      write_json_string (out, metric->units);
      write_string (out, ",\n    \"value\": ");
      write_string (out, g_ascii_dtostr (value, sizeof value, metric->value));
      write_string (out, " }");
    }
  write_string (out, " ]");

  write_string (out, ",\n\"log\":\n");
  shell_perf_log_dump_log (perf_log, out, NULL);
  write_string (out, "\n}\n");

  return g_output_stream_close (out, NULL, error);
}

static int
compare_metrics (gconstpointer a,
                 gconstpointer b)
{
  const Metric *ma = *(const Metric * const *) a;
  const Metric *mb = *(const Metric * const *) b;

  return g_strcmp0 (ma->name, mb->name);
}

static void
print_metrics (void)
{
  g_ptr_array_sort (automation.metrics, compare_metrics);

  g_print ("------------------------------------------------------------\n");
  for (guint i = 0; i < automation.metrics->len; i++)
    {
      Metric *metric = g_ptr_array_index (automation.metrics, i);

      g_print ("# %s\n", metric->description);
      if (metric->value == floor (metric->value) && fabs (metric->value) < 1e15)
        g_print ("%s: %.0f%s\n", metric->name, metric->value, metric->units);
      else
        g_print ("%s: %g%s\n", metric->name, metric->value, metric->units);
    }
  g_print ("------------------------------------------------------------\n");
}

static void
fail (const char *what,
      GError     *error)
{
  g_critical ("Automation: %s: %s", what, error ? error->message : "failed without an error");
  meta_exit (META_EXIT_ERROR);
}

static void
terminate (void)
{
  meta_context_terminate (shell_global_get_context (shell_global_get ()));
}

static void
on_helper_exited (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  /* A helper unused for its idle timeout has already quit */
  if (!reply &&
      !g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) &&
      !g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_NAME_HAS_NO_OWNER))
    fail ("Failed to exit helper", error);
  else
    terminate ();
}

static void
run_test (gpointer user_data)
{
  g_autoptr (GError) error = NULL;
  const char *output_file = g_getenv ("SHELL_PERF_OUTPUT");

  if (!automation.run (&error))
    fail ("Script failed", error);

  if (automation.event)
    shell_perf_log_replay (shell_perf_log_get_default (), replay_event, NULL);

  if (automation.finish && !automation.finish (&error))
    fail ("Script failed", error);

  if (output_file)
    {
      if (!write_output (output_file, &error))
        fail ("Failed to write the performance report", error);
    }
  else
    {
      print_metrics ();
    }

  if (automation.helper_auto_exit)
    {
      g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);

      /* Asynchronously: a helper still starting GTK waits on this
       * compositor, which a blocking call would stop from answering */
      if (bus)
        {
          g_dbus_connection_call (bus, PERF_HELPER_NAME, PERF_HELPER_PATH, PERF_HELPER_IFACE,
                                  "Exit", NULL, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                                  on_helper_exited, NULL);
          return;
        }
    }

  terminate ();
}

static void
on_helper_appeared (GDBusConnection *connection,
                    const char      *name,
                    const char      *name_owner,
                    gpointer         user_data)
{
  if (automation.started)
    return;

  automation.started = TRUE;
  /* outside the name watch's callback, so the test can wait for things */
  g_source_set_name_by_id (g_idle_add_once (run_test, NULL),
                           "[nitronic-shell] automation run test");
}

void
_shell_automation_start (void)
{
  const char *builddir = g_getenv ("NITRONIC_SHELL_BUILDDIR");
  g_autofree char *helper = NULL;
  g_autofree char *timeout = NULL;
  g_autoptr (GError) error = NULL;
  const char *argv[3] = { NULL, NULL, NULL };
  /* A module that needs its windows for longer than the helper's own idle
   * timeout (the waste check's idle minutes) sets this, in seconds */
  const char *helper_timeout = g_getenv ("NITRONIC_SHELL_PERF_HELPER_IDLE_TIMEOUT");

  if (!automation.module)
    return;

  shell_perf_log_set_enabled (shell_perf_log_get_default (), TRUE);

  helper = g_build_filename (builddir ? builddir : GNOME_SHELL_LIBEXECDIR,
                             "nitronic-shell-perf-helper", NULL);
  argv[0] = helper;
  if (helper_timeout)
    argv[1] = timeout = g_strdup_printf ("--idle-timeout=%s", helper_timeout);
  if (!shell_util_try_spawn (argv, &error))
    fail ("Failed to start the perf helper", error);

  automation.helper_watch_id =
    g_bus_watch_name (G_BUS_TYPE_SESSION, PERF_HELPER_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
                      on_helper_appeared, NULL, NULL, NULL);
}
