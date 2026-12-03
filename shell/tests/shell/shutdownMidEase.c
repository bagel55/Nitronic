/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Leaves the shell to exit through the logout teardown with eases running
 * across its main animated parts: the overview's workspace thumbnails
 * expanding (the workspace count crossing their threshold), an app grid
 * page turn (over test apps the module installs, enough for two pages), a notification banner sliding in, the quick settings menu
 * opening and the workspace switcher popup fading in, each checked to be
 * running when the run ends. (The lock screen's eases are left out: the
 * shield needs logind's seats and GDM, which no headless run has; the VM
 * session test locks for real.) Destroying an eased actor ends
 * its ease unfinished, so a done callback that reads state its owner's
 * destroy already cleared crashes here, as GNOME's onComplete (run only for
 * a finished ease) never did. The headless session inhibits animations,
 * which makes every ease instant: the inhibit is lifted and stays lifted,
 * since the run ends mid-ease by design. */
#include <clutter/clutter.h>
#include <meta/meta-workspace-manager.h>
#include <st/st.h>

#include "shell-app-display.h"
#include "shell-box-pointer.h"
#include "shell-global.h"
#include "shell-icon-grid.h"
#include "shell-layout-manager.h"
#include "shell-main.h"
#include "shell-message-tray.h"
#include "shell-notification.h"
#include "shell-overview.h"
#include "shell-panel-button.h"
#include "shell-workspace-switcher-popup.h"
#include "test-util.h"

/* Enough apps for a second app grid page at 1280x720, so Page Down turns one */
#define N_APPS 60

/* Before startup, so the app system finds them as it loads */
G_MODULE_EXPORT void
nitronic_shell_test_init (void)
{
  g_autofree char *dir = g_build_filename (g_get_user_data_dir (), "applications", NULL);

  g_mkdir_with_parents (dir, 0755);
  for (int i = 0; i < N_APPS; i++)
    {
      g_autofree char *path = g_strdup_printf ("%s/io.github.bagel55.Nitronic.TestApp%02d.desktop", dir, i);
      g_autofree char *contents =
        g_strdup_printf ("[Desktop Entry]\nType=Application\nName=Test App %02d\nExec=true\n", i);

      g_file_set_contents (path, contents, -1, NULL);
    }
}

static gboolean
overview_shown (gpointer data)
{
  ShellOverview *overview = shell_overview_get_default ();

  return shell_overview_get_visible (overview) && !shell_overview_get_animation_in_progress (overview);
}

/* The first actor of @type below @actor (only a mapped one if @mapped) */
static ClutterActor *
find_actor_full (ClutterActor *actor, GType type, gboolean mapped)
{
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *found;

      if (G_TYPE_CHECK_INSTANCE_TYPE (child, type) && (!mapped || clutter_actor_is_mapped (child)))
        return child;
      if ((found = find_actor_full (child, type, mapped)))
        return found;
    }
  return NULL;
}

static ClutterActor *
find_actor (ClutterActor *actor, GType type)
{
  return find_actor_full (actor, type, FALSE);
}

static gboolean
overview_hidden (gpointer data)
{
  return !shell_overview_get_visible (shell_overview_get_default ());
}

static gboolean
app_grid_shown (gpointer data)
{
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
  ClutterActor *app_display = find_actor (ui_group, SHELL_TYPE_APP_DISPLAY);

  return app_display && find_actor_full (app_display, SHELL_TYPE_ICON_GRID, TRUE);
}

/* Page Down in the app grid, through its own key binding; returns the
 * grid's scroll adjustment, whose value eases to the next page */
static StAdjustment *
turn_app_grid_page (GError **error)
{
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
  ClutterActor *app_display = find_actor (ui_group, SHELL_TYPE_APP_DISPLAY);
  ClutterBindingPool *pool = clutter_binding_pool_find (g_type_name (SHELL_TYPE_APP_DISPLAY));
  ClutterActor *grid = app_display ? find_actor_full (app_display, SHELL_TYPE_ICON_GRID, TRUE) : NULL;
  StAdjustment *adjustment = NULL;

  if (!pool || !grid)
    {
      (void) test_fail (error, "no app grid to turn a page of");
      return NULL;
    }
  if (shell_icon_grid_get_n_pages (SHELL_ICON_GRID (grid)) < 2)
    {
      (void) test_fail (error, "the app grid has %d page(s), so Page Down turns none",
                        shell_icon_grid_get_n_pages (SHELL_ICON_GRID (grid)));
      return NULL;
    }

  clutter_binding_pool_activate (pool, CLUTTER_KEY_Page_Down, 0, G_OBJECT (app_display));
  st_scrollable_get_adjustments (ST_SCROLLABLE (grid), &adjustment, NULL);
  if (st_adjustment_get_upper (adjustment) <= st_adjustment_get_page_size (adjustment))
    st_scrollable_get_adjustments (ST_SCROLLABLE (grid), NULL, &adjustment);
  return adjustment;
}

/* Adds or removes workspaces across the thumbnails' threshold, so their
 * should-show flips and their expand-fraction ease starts; returns the
 * thumbnails box */
static ClutterActor *
flip_thumbnails (ClutterActor *ui_group)
{
  ShellGlobal *global = shell_global_get ();
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (global);
  guint32 time = shell_global_get_current_time (global);
  ClutterActor *box = find_actor (ui_group, g_type_from_name ("ShellThumbnailsBox"));
  gboolean should_show = FALSE;

  if (!box)
    return NULL;

  g_object_get (box, "should-show", &should_show, NULL);
  if (should_show)
    {
      int n;

      while ((n = meta_workspace_manager_get_n_workspaces (wsm)) > 1)
        meta_workspace_manager_remove_workspace (wsm, meta_workspace_manager_get_workspace_by_index (wsm, n - 1),
                                                 time);
    }
  else
    {
      for (int i = 0; i < 3; i++)
        meta_workspace_manager_append_new_workspace (wsm, FALSE, time);
    }
  return box;
}

/* Startup's own banner (the screen lock one, without GDM) would hold
 * ours in the queue: close every notification first */
static void
clear_notifications (void)
{
  g_autoptr (GList) sources = shell_message_tray_get_sources (shell_main_get_message_tray ());

  for (GList *s = sources; s; s = s->next)
    {
      g_autoptr (GList) notifications = shell_notification_source_get_notifications (s->data);

      for (GList *n = notifications; n; n = n->next)
        shell_notification_destroy (n->data, SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
    }
}

static gboolean
banner_still (gpointer data)
{
  ClutterActor *banner_bin = shell_message_tray_get_banner_bin (shell_main_get_message_tray ());

  return clutter_actor_get_transition (banner_bin, "y") == NULL;
}

static void
show_banner (void)
{
  ShellNotificationSource *source =
    shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  ShellNotification *notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                                                  "source", source,
                                                  "title", "Mid-ease",
                                                  "body", "The shell exits while this slides in",
                                                  NULL);

  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);
}

static gboolean
banner_easing (gpointer data)
{
  ClutterActor *banner_bin = shell_message_tray_get_banner_bin (shell_main_get_message_tray ());

  return clutter_actor_get_transition (banner_bin, "y") != NULL;
}

/* A box pointer (a popup menu's) fading in */
static gboolean
box_pointer_easing (ClutterActor *actor)
{
  for (ClutterActor *child = clutter_actor_get_first_child (actor); child;
       child = clutter_actor_get_next_sibling (child))
    {
      if ((SHELL_IS_BOX_POINTER (child) && clutter_actor_get_transition (child, "opacity")) ||
          box_pointer_easing (child))
        return TRUE;
    }
  return FALSE;
}

static gboolean
open_quick_settings (void)
{
  ClutterActor *indicator = shell_panel_get_indicator (shell_main_get_panel (), "quickSettings");

  if (!indicator || !SHELL_IS_PANEL_BUTTON (indicator))
    return FALSE;
  shell_popup_menu_base_open (shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator)),
                              SHELL_POPUP_ANIMATION_FULL);
  return box_pointer_easing (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  StSettings *settings = st_settings_get ();
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
  ShellWorkspaceSwitcherPopup *popup;
  StAdjustment *adjustment;
  ClutterActor *box;
  gboolean enabled;

  enabled = st_settings_get_enable_animations (settings);
  if (!enabled)
    st_settings_uninhibit_animations (settings);
  enabled = st_settings_get_enable_animations (settings);
  if (!enabled)
    return test_fail (error, "animations are turned off; nothing would be mid-ease at exit");

  clear_notifications ();
  if (!shell_automation_wait_for (banner_still, NULL, 2000))
    return test_fail (error, "the startup banner never finished hiding");

  /* The session starts in the overview's window picker, where showing
   * the apps does nothing (as GNOME's showApps()): leave it first */
  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview never hid");
  shell_overview_show_apps (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_shown, NULL, 5000) ||
      !shell_automation_wait_for (app_grid_shown, NULL, 5000))
    return test_fail (error, "the app grid never finished showing");

  /* The grid's page turn starts in a later before the next frame; give it
   * one, well inside the 300 ms turn */
  if (!(adjustment = turn_app_grid_page (error)))
    return FALSE;
  shell_automation_sleep (50);
  if (!st_adjustment_get_transition (adjustment, "value"))
    return test_fail (error, "the app grid's page turn never started");

  box = flip_thumbnails (ui_group);
  if (!box || !clutter_actor_get_transition (box, "expand-fraction"))
    return test_fail (error, "the workspace thumbnails' expand ease never started");

  /* The banner shows from the tray's state update; its slide-in takes 200 ms */
  show_banner ();
  if (!shell_automation_wait_for (banner_easing, NULL, 150))
    return test_fail (error, "the notification banner never started sliding in");

  if (!open_quick_settings ())
    return test_fail (error, "the quick settings menu never started opening");

  popup = shell_workspace_switcher_popup_new (ui_group);
  shell_workspace_switcher_popup_display (popup, 0);
  if (!clutter_actor_get_transition (CLUTTER_ACTOR (popup), "opacity"))
    return test_fail (error, "the workspace switcher popup never started fading in");

  /* Returning ends the run: the shell exits now, mid-ease */
  return TRUE;
}
