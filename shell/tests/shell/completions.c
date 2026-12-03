/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Work that must finish however it's interrupted, and orders that must hold,
 * as GNOME's JavaScript had them:
 *  - the startup animation hidden part way (a lock in the first second, or
 *    OverviewActive over D-Bus) still completes startup; a transition took
 *    its completion slot and left the input blocker up for the session
 *  - an OSD shown with animations off resets once its timeout passes; its
 *    hide waited for a transition that is never made without animations,
 *    leaving it mapped and fullscreen unredirect off for the session
 *  - banners of equal urgency queue oldest first
 * Each fails on the code before its fix. */
#include <st/st.h>

#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-main.h"
#include "shell-message-tray.h"
#include "shell-notification.h"
#include "shell-osd-window-manager.h"
#include "shell-overview.h"
#include "test-util.h"

/* Startup */

static void
on_startup_done (GObject *source, GAsyncResult *result, gpointer data)
{
  gboolean *done = data;

  shell_overview_run_startup_animation_finish (SHELL_OVERVIEW (source), result, NULL);
  *done = TRUE;
}

static gboolean
flag_set (gpointer data)
{
  return *(gboolean *) data;
}

static gboolean
overview_hidden (gpointer data)
{
  ShellOverview *overview = data;

  return !shell_overview_get_visible (overview) && !shell_overview_get_animation_in_progress (overview);
}

static gboolean
test_startup_interrupted (GError **error)
{
  ShellOverview *overview = shell_overview_get_default ();
  StSettings *settings = st_settings_get ();
  gboolean enabled, lifted = FALSE, done = FALSE, ok = TRUE;

  if (shell_overview_get_visible (overview))
    {
      shell_overview_hide (overview);
      shell_automation_wait_for (overview_hidden, overview, 3000);
    }

  /* Headless rendering inhibits animations, which would finish the startup
   * animation before anything could interrupt it */
  g_object_get (settings, "enable-animations", &enabled, NULL);
  if (!enabled)
    {
      st_settings_uninhibit_animations (settings);
      lifted = TRUE;
    }

  shell_overview_run_startup_animation (overview, NULL, on_startup_done, &done);
  shell_automation_sleep (100);
  shell_overview_hide (overview);   /* part way through */

  if (!shell_automation_wait_for (flag_set, &done, 5000))
    ok = test_fail (error, "the startup animation never completed after a hide during it");
  else if (!shell_automation_wait_for (overview_hidden, overview, 3000))
    ok = test_fail (error, "the overview didn't end up hidden");

  if (lifted)
    st_settings_inhibit_animations (settings);
  return ok;
}

/* OSD */

static void
find_osd_windows (ClutterActor *actor, GPtrArray *found)
{
  GType type = g_type_from_name ("ShellOsdWindow");
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      if (type && G_TYPE_CHECK_INSTANCE_TYPE (child, type))
        g_ptr_array_add (found, child);
      find_osd_windows (child, found);
    }
}

static gboolean
osds_hidden (gpointer data)
{
  GPtrArray *osds = data;

  for (guint i = 0; i < osds->len; i++)
    if (clutter_actor_is_visible (g_ptr_array_index (osds, i)))
      return FALSE;
  return TRUE;
}

static gboolean
test_osd_without_animations (GError **error)
{
  ShellOsdWindowManager *manager = shell_osd_window_manager_get_default ();
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
  g_autoptr (GIcon) icon = g_themed_icon_new ("audio-volume-medium-symbolic");
  g_autoptr (GPtrArray) osds = g_ptr_array_new ();
  gboolean enabled;

  g_object_get (st_settings_get (), "enable-animations", &enabled, NULL);
  if (enabled)
    return test_fail (error, "expected animations off in the headless shell");

  shell_osd_window_manager_show_all (manager, icon, NULL, 0.5, 1);
  find_osd_windows (ui_group, osds);
  if (osds->len == 0 || osds_hidden (osds))
    return test_fail (error, "no OSD showed");

  /* Its hide timeout is 1.5 s */
  if (!shell_automation_wait_for (osds_hidden, osds, 4000))
    return test_fail (error, "the OSD never finished hiding with animations off");
  return TRUE;
}

/* Banner queue */

static gboolean
test_banner_order (GError **error)
{
  ShellMessageTray *tray = shell_main_get_message_tray ();
  ShellNotificationSource *source =
    shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  const char *titles[] = { "A", "B", "C", NULL };
  ShellNotification *ours[3];
  gboolean blocked = shell_message_tray_get_banner_blocked (tray);
  GList *l;
  guint i;
  gboolean ok = TRUE;

  /* Nothing shows, so ours wait in the queue */
  shell_message_tray_set_banner_blocked (tray, TRUE);
  for (i = 0; titles[i]; i++)
    {
      ShellNotification *notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                                                      "source", source,
                                                      "title", titles[i],
                                                      /* past the queue's cap,
                                                       * whatever else is showing */
                                                      "urgency", SHELL_NOTIFICATION_URGENCY_CRITICAL,
                                                      NULL);

      shell_notification_source_add_notification (source, notification);
      ours[i] = notification;
    }

  /* Others may wait too: ours keep their order among themselves */
  for (l = shell_message_tray_peek_queue (tray), i = 0; l && ok; l = l->next)
    {
      const char *title = shell_notification_get_title (l->data);

      if (g_strv_contains (titles, title) && i < 3 && g_strcmp0 (title, titles[i++]) != 0)
        ok = test_fail (error, "banner %u of ours is %s, expected %s", i - 1, title, titles[i - 1]);
    }
  if (ok && i != 3)
    ok = test_fail (error, "%u of our banners queued, expected 3", i);

  /* Gone before banners flow again, so they don't show over later modules */
  for (i = 0; i < 3; i++)
    {
      shell_notification_destroy (ours[i], SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
      g_object_unref (ours[i]);
    }
  shell_message_tray_set_banner_blocked (tray, blocked);
  return ok;
}

gboolean
nitronic_shell_test_run (GError **error)
{
  return test_osd_without_animations (error) &&
         test_banner_order (error) &&
         test_startup_interrupted (error);
}
