/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Activating a window the way the shell does it for the user (a preview's
 * click, Alt+Tab, a "window is ready" notification): its workspace becomes
 * the active one with the window focused, the overview leaves and the
 * calendar closes, as GNOME's Main.activateWindow did. Then a window
 * preview's layout hands its windows back in the order they were added,
 * which its "close all" relies on to close the bottom-most first. */
#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>
#include <meta/workspace.h>

#include "shell-global.h"
#include "shell-main.h"
#include "shell-overview.h"
#include "shell-panel.h"
#include "shell-panel-button.h"
#include "shell-popup-menu.h"
#include "shell-window-preview-layout.h"
#include "test-util.h"

static gboolean
overview_settled (gpointer data)
{
  ShellOverview *overview = shell_overview_get_default ();

  return shell_overview_get_visible (overview) == GPOINTER_TO_INT (data) &&
         !shell_overview_get_animation_in_progress (overview);
}

/* The normal windows on screen, oldest first by stable sequence */
static GPtrArray *
normal_windows (void)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
  GPtrArray *windows = g_ptr_array_new ();

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (window && meta_window_get_window_type (window) == META_WINDOW_NORMAL)
        g_ptr_array_add (windows, window);
    }
  return windows;
}

static gboolean
window_focused (gpointer data)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  return meta_display_get_focus_window (display) == data;
}

static gboolean
check_activate (GError **error)
{
  ShellOverview *overview = shell_overview_get_default ();
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  ClutterActor *indicator = shell_panel_get_indicator (shell_main_get_panel (), "dateMenu");
  ShellPopupMenuBase *calendar = indicator && SHELL_IS_PANEL_BUTTON (indicator)
    ? shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator))
    : NULL;
  g_autoptr (GPtrArray) windows = normal_windows ();
  MetaWindow *window;

  if (!calendar)
    return test_fail (error, "the panel has no calendar");
  if (windows->len < 2)
    return test_fail (error, "%u test windows, wanted 2", windows->len);
  window = g_ptr_array_index (windows, 0);
  if (meta_workspace_manager_get_n_workspaces (wsm) < 2)
    return test_fail (error, "no second workspace to move a window to");
  meta_window_change_workspace_by_index (window, 1, FALSE);
  shell_automation_wait_leisure ();
  if (meta_workspace_manager_get_active_workspace_index (wsm) != 0)
    return test_fail (error, "moving a window switched workspaces");

  shell_overview_show (overview);
  if (!shell_automation_wait_for (overview_settled, GINT_TO_POINTER (TRUE), 10000))
    return test_fail (error, "the overview didn't open");
  shell_popup_menu_base_open (calendar, SHELL_POPUP_ANIMATION_NONE);
  if (!shell_popup_menu_base_get_is_open (calendar))
    return test_fail (error, "the calendar didn't open");

  shell_overview_activate_window (overview, window, 0, -1);
  if (!shell_automation_wait_for (window_focused, window, 5000))
    return test_fail (error, "the activated window didn't take focus");
  if (meta_workspace_manager_get_active_workspace_index (wsm) != 1)
    return test_fail (error, "the window's workspace isn't the active one (%d)",
                      meta_workspace_manager_get_active_workspace_index (wsm));
  if (shell_popup_menu_base_get_is_open (calendar))
    return test_fail (error, "the calendar stayed open");
  if (!shell_automation_wait_for (overview_settled, GINT_TO_POINTER (FALSE), 10000))
    return test_fail (error, "the overview didn't leave");
  shell_automation_sleep (300);
  return TRUE;
}

static gboolean
check_preview_order (GError **error)
{
  g_autoptr (GPtrArray) windows = normal_windows ();
  ShellWindowPreviewLayout *layout;
  ClutterActor *box, *clones[3] = { NULL };
  /* Added out of stacking order, so neither stacking nor the hash order
   * matches by luck */
  const guint added[3] = { 2, 0, 1 };
  gboolean ok = TRUE;
  GList *got;
  guint i;

  if (windows->len < 3)
    return test_fail (error, "%u test windows, wanted 3", windows->len);
  layout = g_object_new (SHELL_TYPE_WINDOW_PREVIEW_LAYOUT, NULL);
  box = clutter_actor_new ();
  g_object_ref_sink (box);
  clutter_actor_set_layout_manager (box, CLUTTER_LAYOUT_MANAGER (layout));
  for (i = 0; i < 3; i++)
    clones[i] = shell_window_preview_layout_add_window (layout, g_ptr_array_index (windows, added[i]));

  got = shell_window_preview_layout_get_windows (layout);
  for (i = 0; ok && i < 3; i++)
    if (g_list_nth_data (got, i) != g_ptr_array_index (windows, added[i]))
      ok = test_fail (error, "the layout's window %u isn't the %u-th added", i, i);
  g_list_free (got);

  /* The middle one goes; the others keep their order */
  if (ok)
    {
      clutter_actor_destroy (clones[1]);
      got = shell_window_preview_layout_get_windows (layout);
      if (g_list_length (got) != 2 ||
          g_list_nth_data (got, 0) != g_ptr_array_index (windows, added[0]) ||
          g_list_nth_data (got, 1) != g_ptr_array_index (windows, added[2]))
        ok = test_fail (error, "removing a window reordered the others");
      g_list_free (got);
    }

  clutter_actor_destroy (box);
  g_object_unref (box);
  return ok;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  gboolean ok;

  shell_automation_wait_leisure ();
  for (int i = 0; i < 3; i++)
    shell_automation_create_test_window (320, 240, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (500);

  ok = check_preview_order (error) && check_activate (error);

  shell_automation_destroy_test_windows ();
  shell_automation_sleep (1000);
  return ok;
}
