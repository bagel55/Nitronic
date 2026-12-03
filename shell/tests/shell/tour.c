/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Walks through as much of the shell as a headless run can reach, by the
 * keys a user presses and the calls the shell's own code makes: the
 * overview and its search, the app grid, the window switcher and cycler
 * (closing windows from its window list), workspaces,
 * the screenshot UI, the run dialog, the calendar and notifications, quick
 * settings, OSDs, the on-screen keyboard and the lock screen. It asserts
 * little itself; it exists so the sanitizer build (the testing skill)
 * walks these paths and reports any invalid access or leak on them. */
#include <clutter/clutter.h>

#include "shell-app-system.h"
#include "shell-app.h"
#include "shell-global.h"
#include "shell-main.h"
#include "shell-notification.h"
#include "shell-overview.h"
#include "shell-panel-button.h"
#include "shell-screen-shield.h"
#include "shell-window-tracker.h"
#include "test-util.h"

static ClutterVirtualInputDevice *keyboard;

static void
key (guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
}

/* Presses @keyval with the modifiers in @mods (keyvals, 0-terminated) held. */
static void
chord (guint keyval, ...)
{
  va_list ap;
  guint mods[4];
  int n = 0, mod;

  va_start (ap, keyval);
  while (n < 4 && (mod = va_arg (ap, guint)) != 0)
    mods[n++] = mod;
  va_end (ap);

  for (int i = 0; i < n; i++)
    key (mods[i], TRUE);
  key (keyval, TRUE);
  key (keyval, FALSE);
  for (int i = n - 1; i >= 0; i--)
    key (mods[i], FALSE);
  shell_automation_sleep (600);
}

static void
tap (guint keyval)
{
  chord (keyval, 0);
}

static void
type (const char *text)
{
  for (const char *p = text; *p; p++)
    {
      key (*p, TRUE);
      key (*p, FALSE);
      shell_automation_sleep (60);
    }
  shell_automation_sleep (600);
}

static ShellPopupMenuBase *
get_menu (const char *role)
{
  ClutterActor *indicator = shell_panel_get_indicator (shell_main_get_panel (), role);

  return indicator && SHELL_IS_PANEL_BUTTON (indicator)
    ? shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator))
    : NULL;
}

static void
open_and_close_menu (const char *role)
{
  ShellPopupMenuBase *menu = get_menu (role);

  if (!menu)
    return;
  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FULL);
  shell_automation_sleep (600);
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Return);
  shell_automation_sleep (400);
  tap (CLUTTER_KEY_Escape);
  tap (CLUTTER_KEY_Escape);
  shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
  shell_automation_sleep (400);
}

static void
notify (const char *title, const char *body)
{
  ShellNotificationSource *source =
    shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  ShellNotification *notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                                                  "source", source,
                                                  "title", title,
                                                  "body", body,
                                                  NULL);

  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);
}

/* The app switcher's window list, if one is on screen */
static gboolean
window_list_shown (ClutterActor *actor)
{
  GType type = g_type_from_name ("ShellThumbnailSwitcher");
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      if (type && G_TYPE_CHECK_INSTANCE_TYPE (child, type) &&
          clutter_actor_is_mapped (child) && clutter_actor_get_opacity (child) > 0)
        return TRUE;
      if (window_list_shown (child))
        return TRUE;
    }
  return FALSE;
}

static gboolean
window_list_gone (gpointer data)
{
  return !window_list_shown (data);
}

/* Each running app's most recent window, before the switcher activates one */
static GHashTable *
most_recent_windows (void)
{
  GHashTable *recent = g_hash_table_new (NULL, NULL);
  g_autoptr (GSList) apps = shell_app_system_get_running (shell_app_system_get_default ());

  for (GSList *l = apps; l; l = l->next)
    {
      g_autoptr (GSList) windows = shell_app_get_windows (l->data);

      if (windows)
        g_hash_table_insert (recent, l->data, windows->data);
    }
  return recent;
}

static gboolean
overview_hidden (gpointer data)
{
  return !shell_overview_get_visible (shell_overview_get_default ());
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ClutterSeat *seat = clutter_backend_get_default_seat (
    clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (global)))));
  ShellScreenShield *shield = shell_main_get_screen_shield ();
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (global));
  g_autoptr (GHashTable) recent = NULL;
  MetaWindow *focus;

  keyboard = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);

  shell_automation_create_test_window (640, 480, FALSE, FALSE, TRUE, TRUE);
  shell_automation_create_test_window (400, 300, TRUE, FALSE, TRUE, FALSE);
  shell_automation_create_test_window (800, 600, FALSE, TRUE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (1000);

  g_debug ("tour: overview, search, app grid");
  tap (CLUTTER_KEY_Super_L);
  type ("set");
  tap (CLUTTER_KEY_Down);
  tap (CLUTTER_KEY_BackSpace);
  tap (CLUTTER_KEY_BackSpace);
  tap (CLUTTER_KEY_BackSpace);
  type ("zzzz");
  tap (CLUTTER_KEY_Escape);
  tap (CLUTTER_KEY_Super_L);
  tap (CLUTTER_KEY_Page_Down);
  tap (CLUTTER_KEY_Page_Up);
  tap (CLUTTER_KEY_Right);
  tap (CLUTTER_KEY_Escape);
  tap (CLUTTER_KEY_Escape);
  shell_automation_wait_for (overview_hidden, NULL, 5000);
  chord (CLUTTER_KEY_a, CLUTTER_KEY_Super_L, 0);
  tap (CLUTTER_KEY_Right);
  tap (CLUTTER_KEY_Down);
  tap (CLUTTER_KEY_Escape);
  tap (CLUTTER_KEY_Escape);
  shell_automation_wait_for (overview_hidden, NULL, 5000);

  g_debug ("tour: window switcher");
  key (CLUTTER_KEY_Alt_L, TRUE);
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  shell_automation_sleep (500);
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  shell_automation_sleep (300);
  key (CLUTTER_KEY_grave, TRUE);
  key (CLUTTER_KEY_grave, FALSE);
  shell_automation_sleep (300);
  /* Into the window row and back up out of it */
  tap (CLUTTER_KEY_Down);
  shell_automation_sleep (300);
  tap (CLUTTER_KEY_Right);
  tap (CLUTTER_KEY_Up);
  if (!shell_automation_wait_for (window_list_gone, stage, 2000))
    return test_fail (error, "the app switcher's window list stayed after Up");
  /* Up left the window row: releasing activates the app, so its most
   * recent window, not the one Right had picked */
  recent = most_recent_windows ();
  key (CLUTTER_KEY_Alt_L, FALSE);
  shell_automation_sleep (600);
  focus = meta_display_get_focus_window (shell_global_get_display (global));
  if (focus)
    {
      ShellApp *app = shell_window_tracker_get_window_app (shell_window_tracker_get_default (), focus);
      MetaWindow *want = app ? g_hash_table_lookup (recent, app) : NULL;

      g_clear_object (&app);
      if (want && want != focus)
        return test_fail (error, "Alt+Tab from the window row focused %s, not its app's most recent window",
                          meta_window_get_title (focus));
    }
  chord (CLUTTER_KEY_Escape, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_Tab, CLUTTER_KEY_Control_L, CLUTTER_KEY_Alt_L, 0);
  tap (CLUTTER_KEY_Escape);

  g_debug ("tour: window cycler");
  for (int i = 0; i < 4; i++)
    chord (CLUTTER_KEY_F6, CLUTTER_KEY_Alt_L, 0);
  chord (CLUTTER_KEY_Escape, CLUTTER_KEY_Alt_L, 0);

  g_debug ("tour: workspaces");
  chord (CLUTTER_KEY_Page_Down, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_Page_Down, CLUTTER_KEY_Super_L, CLUTTER_KEY_Shift_L, 0);
  chord (CLUTTER_KEY_Page_Up, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_End, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_Home, CLUTTER_KEY_Super_L, 0);

  g_debug ("tour: window states");
  chord (CLUTTER_KEY_Up, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_Down, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_Left, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_Right, CLUTTER_KEY_Super_L, 0);
  chord (CLUTTER_KEY_h, CLUTTER_KEY_Super_L, 0);

  g_debug ("tour: closing a window from the app switcher's window list");
  key (CLUTTER_KEY_Alt_L, TRUE);
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  shell_automation_sleep (500);
  key (CLUTTER_KEY_Down, TRUE);
  key (CLUTTER_KEY_Down, FALSE);
  shell_automation_sleep (300);
  key (CLUTTER_KEY_w, TRUE);
  key (CLUTTER_KEY_w, FALSE);
  shell_automation_sleep (500);
  key (CLUTTER_KEY_w, TRUE);
  key (CLUTTER_KEY_w, FALSE);
  shell_automation_sleep (500);
  key (CLUTTER_KEY_Alt_L, FALSE);
  shell_automation_sleep (600);

  /* The helper quits after 30 s without a call: close its windows now */
  g_debug ("tour: closing windows");
  shell_automation_destroy_test_windows ();
  shell_automation_sleep (1000);

  g_debug ("tour: run dialog");
  chord (CLUTTER_KEY_F2, CLUTTER_KEY_Alt_L, 0);
  type ("xyz");
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Escape);

  g_debug ("tour: screenshot UI");
  tap (CLUTTER_KEY_Print);
  shell_automation_sleep (800);
  tap (CLUTTER_KEY_v);
  tap (CLUTTER_KEY_s);
  tap (CLUTTER_KEY_w);
  tap (CLUTTER_KEY_Escape);

  g_debug ("tour: notifications and calendar");
  for (int i = 0; i < 4; i++)
    {
      g_autofree char *title = g_strdup_printf ("Notification %d", i);
      notify (title, "A body long enough to wrap onto a second line in the banner and the list");
      shell_automation_sleep (300);
    }
  chord (CLUTTER_KEY_v, CLUTTER_KEY_Super_L, 0);
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Delete);
  tap (CLUTTER_KEY_Escape);
  open_and_close_menu ("dateMenu");

  g_debug ("tour: quick settings and other indicators");
  open_and_close_menu ("quickSettings");
  open_and_close_menu ("keyboard");
  open_and_close_menu ("a11y");

  g_debug ("tour: OSDs");
  tap (CLUTTER_KEY_AudioRaiseVolume);
  tap (CLUTTER_KEY_AudioMute);
  tap (CLUTTER_KEY_MonBrightnessUp);

  g_debug ("tour: end session dialog");
  chord (CLUTTER_KEY_Delete, CLUTTER_KEY_Control_L, CLUTTER_KEY_Alt_L, 0);
  shell_automation_sleep (800);
  tap (CLUTTER_KEY_Escape);

  g_debug ("tour: lock screen");
  /* No screen shield without logind's session (the headless run) */
  if (shield)
    {
      shell_screen_shield_lock (shield, TRUE);
      shell_automation_sleep (1500);
      tap (CLUTTER_KEY_space);
      shell_automation_sleep (800);
      type ("wrong");
      tap (CLUTTER_KEY_Escape);
      shell_screen_shield_deactivate (shield, FALSE);
      shell_automation_sleep (1500);
    }

  tap (CLUTTER_KEY_Super_L);
  tap (CLUTTER_KEY_Super_L);
  shell_automation_wait_for (overview_hidden, NULL, 5000);

  g_clear_object (&keyboard);
  return TRUE;
}
