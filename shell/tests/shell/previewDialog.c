/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A modal dialog attached to a window shows in the window's preview. When
 * the dialog closes, its close effect keeps its actor after the
 * compositor let go of the window, and the actor drops the last ref on
 * the window before it emits "destroy": the preview must still let go of
 * the dialog cleanly. Windows animate only once the overview closes, so
 * this closes the dialog as the overview starts closing, then opens and
 * closes it again: the steps that left the hidden overview holding a
 * freed window. Then the everyday case: a dialog closed at normal speed
 * while the overview is hidden, between two visits to the overview. */
#include <clutter/clutter.h>
#include <st/st.h>
#include <meta/display.h>
#include <meta/meta-window-actor.h>
#include <meta/window.h>

#include "shell-global.h"
#include "shell-overview.h"
#include "shell-schemas.h"
#include "test-util.h"

static gboolean
overview_settled (gpointer data)
{
  ShellOverview *overview = shell_overview_get_default ();

  return shell_overview_get_visible (overview) == GPOINTER_TO_INT (data) &&
         !shell_overview_get_animation_in_progress (overview);
}

static gboolean
set_overview (gboolean visible, GError **error)
{
  if (visible)
    shell_overview_show (shell_overview_get_default ());
  else
    shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_settled, GINT_TO_POINTER (visible), 10000))
    return test_fail (error, "the overview didn't %s", visible ? "open" : "close");
  shell_automation_sleep (300);
  return TRUE;
}

static MetaWindow *
find_dialog (void)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (window && meta_window_is_attached_dialog (window))
        return window;
    }
  return NULL;
}

static gboolean
dialog_gone (gpointer data)
{
  return find_dialog () == NULL;
}

/* Opens and closes the overview, closes a fresh dialog with the overview
 * hidden, waits for its actor to go, then visits the overview again */
static gboolean
close_dialog_outside_overview (MetaDisplay *display, GError **error)
{
  MetaWindow *dialog;

  shell_automation_create_test_child_window (300, 200, TRUE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (500);
  dialog = find_dialog ();
  if (!dialog)
    return test_fail (error, "the second modal dialog isn't attached to its window");
  if (!set_overview (TRUE, error) || !set_overview (FALSE, error))
    return FALSE;
  meta_window_delete (dialog, meta_display_get_current_time_roundtrip (display));
  if (!shell_automation_wait_for (dialog_gone, NULL, 5000))
    return test_fail (error, "the dialog didn't close with the overview hidden");
  shell_automation_sleep (300);
  return set_overview (TRUE, error) && set_overview (FALSE, error);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  g_autoptr (GSettings) compositor = g_settings_new (COMPOSITOR_SCHEMA);
  StSettings *settings = st_settings_get ();
  MetaWindow *dialog;
  gboolean ok;

  shell_automation_wait_leisure ();
  /* Window close effects are what keep a dialog's actor past its window */
  if (!st_settings_get_enable_animations (settings))
    st_settings_uninhibit_animations (settings);
  if (!st_settings_get_enable_animations (settings))
    return test_fail (error, "animations are turned off; no close effect would run");
  /* The session's default; a bare test run reads the compositor's own */
  g_settings_set_boolean (compositor, "attach-modal-dialogs", TRUE);
  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_create_test_child_window (300, 200, TRUE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (500);

  dialog = find_dialog ();
  if (!dialog)
    {
      g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
      g_autoptr (GString) types = g_string_new (NULL);

      for (GList *l = actors; l; l = l->next)
        {
          MetaWindow *window = meta_window_actor_get_meta_window (l->data);

          if (!window)
            continue;
          g_string_append_printf (types, " %d%s", meta_window_get_window_type (window),
                                  meta_window_get_transient_for (window) ? "(transient)" : "");
        }
      return test_fail (error, "the modal dialog isn't attached to its window; window types:%s",
                        types->str);
    }

  /* The dialog closes while the overview closes, slowed so the client's
   * answer lands inside the close */
  ok = set_overview (TRUE, error);
  if (ok)
    {
      st_settings_set_slow_down_factor (settings, 8);
      shell_overview_hide (shell_overview_get_default ());
      meta_window_delete (dialog, meta_display_get_current_time_roundtrip (display));
      if (!shell_automation_wait_for (dialog_gone, NULL, 5000))
        ok = test_fail (error, "the dialog didn't close");
      else if (!shell_overview_get_animation_in_progress (shell_overview_get_default ()))
        ok = test_fail (error, "the dialog closed after the overview did");
      if (ok && !shell_automation_wait_for (overview_settled, GINT_TO_POINTER (FALSE), 10000))
        ok = test_fail (error, "the overview didn't close");
      st_settings_set_slow_down_factor (settings, 1);
      shell_automation_sleep (300);
    }
  ok = ok && set_overview (TRUE, error) && set_overview (FALSE, error);
  ok = ok && close_dialog_outside_overview (display, error);

  shell_automation_destroy_test_windows ();
  /* Past the windows' close effects: a logout in the middle of one is
   * shutdownMidEase's ground */
  shell_automation_sleep (1000);
  g_settings_reset (compositor, "attach-modal-dialogs");
  return ok;
}
