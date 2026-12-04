/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The waste check's idle windows (nix/tests/waste.nix). Startup's tail runs
 * for a minute after leisure (deferred work at 20 s, icon theme rescans), so
 * the shell first rests 60 s; then a 60 s window counts what it does with
 * nobody using it: dispatches, context switches per thread, frames drawn.
 * A headless session starts in the overview, where the bar's backdrop blur is
 * off, so that window is `idle-overview`; `idle` is the desktop the owner
 * rests on: the overview hidden and one test window open. Its second 60 s
 * window, with strace attached by the check, counts syscalls; it comes second
 * because ptrace stops inflate the context switches. The perf log's
 * statistics timer, which only automation runs have, is off. Each window
 * starts half a minute past a minute, so the clocks' minute tick falls in its
 * middle, once, never at an edge. The check runs this module with the test
 * windows' helper kept for longer than its 30 s idle timeout
 * (NITRONIC_SHELL_PERF_HELPER_IDLE_TIMEOUT), so no call to it lands in a
 * window. */
#include <clutter/clutter.h>
#include <glib/gstdio.h>

#include "shell-global.h"
#include "shell-overview.h"
#include "shell-perf-log.h"
#include "test-util.h"
#include "waste-counters.h"

#define REST_MS (60 * 1000)
#define WINDOW_MS (60 * 1000)
/* Outlasts what opening the test window leaves behind (its app's icon) */
#define WINDOW_REST_MS (20 * 1000)

static gint64 frames;

static void
on_after_paint (ClutterStage *stage, ClutterStageView *view, ClutterFrame *frame, gpointer data)
{
  frames++;
}

/* Sleeps until 30 s past a minute */
static void
align_to_half_minute (void)
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  int ms = g_date_time_get_second (now) * 1000 + g_date_time_get_microsecond (now) / 1000;

  shell_automation_sleep ((30000 - ms + 60000) % 60000);
}

static gboolean
overview_hidden (gpointer data)
{
  return !shell_overview_get_visible (shell_overview_get_default ());
}

static void
count_window (ClutterStage *stage,
              const char   *name)
{
  gulong id;

  align_to_half_minute ();
  frames = 0;
  id = g_signal_connect (stage, "after-paint", G_CALLBACK (on_after_paint), NULL);
  waste_begin (name);
  shell_automation_sleep (WINDOW_MS);
  waste_set ("frames", frames);
  waste_end (name);
  g_signal_handler_disconnect (stage, id);
}

static char *
out_path (const char *name)
{
  return g_build_filename (g_getenv ("WASTE_OUT") ? g_getenv ("WASTE_OUT") : ".", name, NULL);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  g_autofree char *attach = out_path ("strace-attach");
  g_autofree char *attached = out_path ("strace-attached");
  g_autofree char *detach = out_path ("strace-detach");
  g_autofree char *pid = g_strdup_printf ("%d\n", getpid ());
  int waited;

  shell_automation_wait_leisure ();
  shell_perf_log_set_enabled (shell_perf_log_get_default (), FALSE);
  shell_automation_sleep (REST_MS);

  count_window (stage, "idle-overview");

  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview didn't close");
  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (WINDOW_REST_MS);
  shell_automation_wait_leisure ();
  count_window (stage, "idle");

  /* Asks the check to attach strace, and waits until it has */
  if (!g_file_set_contents (attach, pid, -1, error))
    return FALSE;
  for (waited = 0; !g_file_test (attached, G_FILE_TEST_EXISTS) && waited < 60000; waited += 200)
    shell_automation_sleep (200);
  if (!g_file_test (attached, G_FILE_TEST_EXISTS))
    return test_fail (error, "strace never attached for the idle syscall window");
  align_to_half_minute ();
  waste_mark ("idle-syscalls-begin");
  shell_automation_sleep (WINDOW_MS);
  waste_mark ("idle-syscalls-end");
  if (!g_file_set_contents (detach, pid, -1, error))
    return FALSE;
  /* strace detaches before the shell's teardown starts */
  for (waited = 0; g_file_test (attached, G_FILE_TEST_EXISTS) && waited < 30000; waited += 200)
    shell_automation_sleep (200);
  /* A window still open when the helper exits at teardown is unmanaged
   * after the shell's global is gone */
  shell_automation_destroy_test_windows ();
  return TRUE;
}
