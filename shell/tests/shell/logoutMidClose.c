/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Leaves the shell to exit through the logout teardown while a window's
 * close effect runs. The teardown moves the window group out of the UI
 * group, which makes Clutter stop every transition in it; stopping the
 * close effect's first transition runs its done callback, which completes
 * the destroy and so removes the window actor's other transitions while
 * Clutter is still going through them ("g_hash_table_iter_next: version").
 * The headless session inhibits animations, which makes the effect instant:
 * the inhibit is lifted and the effect slowed, and stays so, since the run
 * ends mid-effect by design. */
#include <clutter/clutter.h>
#include <st/st.h>

#include "shell-global.h"
#include "shell-overview.h"
#include "test-util.h"

/* Long enough that the close effect is still running at shutdown */
#define SLOW_DOWN 40.0

static GPtrArray *closing;

static gboolean
close_effect_running (gpointer data)
{
  for (guint i = 0; i < closing->len; i++)
    if (clutter_actor_get_transition (g_ptr_array_index (closing, i), "opacity"))
      return TRUE;
  return FALSE;
}

/* Before the layout manager's own handler, which moves the window group */
static void
on_shutdown (gpointer data)
{
  if (!close_effect_running (NULL))
    g_critical ("Logout mid close: the close effect ended before the shutdown, so it tested nothing");
  g_clear_pointer (&closing, g_ptr_array_unref);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  StSettings *settings = st_settings_get ();
  GList *actors;

  shell_overview_hide (shell_overview_get_default ());
  shell_automation_wait_leisure ();

  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, TRUE);
  shell_automation_wait_test_windows ();
  shell_automation_wait_leisure ();

  closing = g_ptr_array_new_with_free_func (g_object_unref);
  actors = shell_global_get_window_actors (shell_global_get ());
  for (GList *l = actors; l; l = l->next)
    g_ptr_array_add (closing, g_object_ref (l->data));
  g_list_free (actors);
  if (closing->len == 0)
    return test_fail (error, "the test window has no window actor");

  if (!st_settings_get_enable_animations (settings))
    st_settings_uninhibit_animations (settings);
  if (!st_settings_get_enable_animations (settings))
    return test_fail (error, "animations are turned off; the close effect would be instant");
  st_settings_set_slow_down_factor (settings, SLOW_DOWN);

  shell_automation_destroy_test_windows ();
  if (!shell_automation_wait_for (close_effect_running, NULL, 5000))
    return test_fail (error, "closing the test window started no close effect");

  g_signal_connect (shell_global_get (), "shutdown", G_CALLBACK (on_shutdown), NULL);
  return TRUE;
}
