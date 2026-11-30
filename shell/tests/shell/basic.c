/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests the most important (basic) functionality of the shell. */
#include "shell-dash.h"
#include "shell-global.h"
#include "shell-main.h"
#include "shell-notification.h"
#include "shell-overview.h"
#include "shell-panel-button.h"
#include "test-util.h"

static gboolean top_bar_nav;
static gboolean notification_shown;
static gboolean notification_closed;
static gboolean window_picker_shown;
static gboolean app_picker_shown;

static ShellPopupMenuBase *
get_menu (const char *role)
{
  ClutterActor *indicator = shell_panel_get_indicator (shell_main_get_panel (), role);

  return indicator && SHELL_IS_PANEL_BUTTON (indicator)
    ? shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator))
    : NULL;
}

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

static void
on_request_banner (void)
{
  shell_automation_event ("notificationShowDone");
}

static void
on_notification_destroy (void)
{
  shell_automation_event ("notificationCloseDone");
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellOverview *overview = shell_overview_get_default ();
  ShellPanel *panel = shell_main_get_panel ();
  ShellPopupMenuManager *menu_manager = shell_panel_get_menu_manager (panel);
  ShellNotificationSource *source;
  ShellNotification *notification;
  ShellPopupMenuBase *menu, *active;

  g_debug ("Running basic perf test");

  shell_automation_define_event ("topBarNavStart", "Starting to navigate the top bar");
  shell_automation_define_event ("topBarNavDone", "Done navigating the top bar");
  shell_automation_define_event ("notificationShowStart", "Showing a notification");
  shell_automation_define_event ("notificationShowDone", "Done showing a notification");
  shell_automation_define_event ("notificationCloseStart", "Closing a notification");
  shell_automation_define_event ("notificationCloseDone", "Done closing a notification");
  shell_automation_define_event ("overviewShowStart", "Starting to show the overview");
  shell_automation_define_event ("overviewShowDone", "Overview finished showing");
  shell_automation_define_event ("applicationsShowStart", "Starting to switch to applications view");
  shell_automation_define_event ("applicationsShowDone", "Done switching to applications view");

  g_signal_connect (overview, "shown", G_CALLBACK (on_overview_shown), NULL);

  shell_automation_sleep (1000);

  /* navigate through the top bar */
  g_debug ("Navigate through top bar");
  shell_automation_event ("topBarNavStart");
  menu = get_menu ("quickSettings");
  if (!menu)
    return test_fail (error, "No quick settings menu");
  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FULL);
  shell_automation_sleep (400);

  while ((active = shell_popup_menu_manager_get_active_menu (menu_manager)) &&
         st_widget_navigate_focus (ST_WIDGET (panel),
                                   shell_popup_menu_base_get_source_actor (active),
                                   ST_DIR_TAB_BACKWARD, FALSE))
    shell_automation_sleep (400);
  shell_automation_event ("topBarNavDone");

  shell_automation_sleep (1000);

  /* notification */
  g_debug ("Show notification message");
  source = shell_notification_manager_get_system_source (shell_notification_manager_get_default ());

  shell_automation_event ("notificationShowStart");
  g_signal_connect (source, "notification-request-banner", G_CALLBACK (on_request_banner), NULL);

  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "title", "A test notification",
                               NULL);
  shell_notification_source_add_notification (source, notification);
  shell_automation_sleep (400);

  g_debug ("Show date menu");
  menu = get_menu ("dateMenu");
  if (!menu)
    return test_fail (error, "No date menu");
  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FULL);
  shell_automation_sleep (400);

  shell_automation_event ("notificationCloseStart");
  g_signal_connect (notification, "destroy", G_CALLBACK (on_notification_destroy), NULL);

  g_debug ("Destroy notification message");
  shell_notification_destroy (notification, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
  g_object_unref (notification);
  shell_automation_sleep (400);

  g_debug ("Close date menu");
  shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
  shell_automation_wait_leisure ();

  shell_automation_sleep (1000);

  /* overview (window picker) */
  shell_automation_event ("overviewShowStart");
  shell_overview_show (overview);
  shell_automation_wait_leisure ();
  shell_overview_hide (overview);
  shell_automation_wait_leisure ();

  shell_automation_sleep (1000);

  /* overview (app picker) */
  g_debug ("Showing overview");
  shell_overview_show (overview);
  shell_automation_wait_leisure ();

  shell_automation_event ("applicationsShowStart");
  g_debug ("Showing applications");
  st_button_set_checked (get_show_apps_button (), TRUE);
  shell_automation_wait_leisure ();
  shell_automation_event ("applicationsShowDone");
  g_debug ("Hiding applications");
  st_button_set_checked (get_show_apps_button (), FALSE);
  shell_automation_wait_leisure ();

  g_debug ("Hiding overview");
  shell_overview_hide (overview);
  shell_automation_wait_leisure ();

  g_debug ("Finished basic perf test");
  return TRUE;
}

G_MODULE_EXPORT void
nitronic_shell_test_event (gint64        time,
                           const char   *name,
                           const GValue *arg)
{
  if (g_str_equal (name, "script.topBarNavDone"))
    top_bar_nav = TRUE;
  else if (g_str_equal (name, "script.notificationShowDone"))
    notification_shown = TRUE;
  else if (g_str_equal (name, "script.notificationCloseDone"))
    notification_closed = TRUE;
  else if (g_str_equal (name, "script.overviewShowDone"))
    window_picker_shown = TRUE;
  else if (g_str_equal (name, "script.applicationsShowDone"))
    app_picker_shown = TRUE;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_finish (GError **error)
{
  if (!top_bar_nav)
    return test_fail (error, "Failed to navigate top bar");
  if (!notification_shown)
    return test_fail (error, "Failed to show notification");
  if (!notification_closed)
    return test_fail (error, "Failed to close notification");
  if (!window_picker_shown)
    return test_fail (error, "Failed to show window picker");
  if (!app_picker_shown)
    return test_fail (error, "Failed to show app picker");
  return TRUE;
}
