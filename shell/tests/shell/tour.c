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

/* Virtual keys reach the shell through the backend's input thread, which
 * no main loop condition can see, so each key event gets time to land */
#define KEY_LANDING_MS 100

static void
key (guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (KEY_LANDING_MS);
}

/* Presses @keyval with the modifiers in @mods (keyvals, 0-terminated) held. */
/* Waits for the shell to go idle, at most 5 s. A stuck animation or relayout
 * never reaches leisure, so instead of hanging the run it is recorded and
 * the tour fails at its end. */
static gboolean leisure_reached;
static gboolean leisure_stuck;

static void
on_leisure (gpointer data)
{
  leisure_reached = TRUE;
}

static gboolean
leisure_flag (gpointer data)
{
  return leisure_reached;
}

static void
settle (void)
{
  leisure_reached = FALSE;
  shell_global_run_at_leisure (shell_global_get (), on_leisure, NULL, NULL);
  if (!shell_automation_wait_for (leisure_flag, NULL, 5000))
    leisure_stuck = TRUE;
}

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
  settle ();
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
    }
  /* Outlasts the search's 150 ms debounce, so the results are on screen
   * before the next key */
  shell_automation_sleep (300);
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
  settle ();
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Return);
  tap (CLUTTER_KEY_Escape);
  tap (CLUTTER_KEY_Escape);
  shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
  settle ();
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

static ClutterActor *stage;

/* Whether an actor of the type named @type_name is on screen */
static gboolean
shown (ClutterActor *actor,
       const char   *type_name)
{
  GType type = g_type_from_name (type_name);
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      if (type && G_TYPE_CHECK_INSTANCE_TYPE (child, type) &&
          clutter_actor_is_mapped (child) && clutter_actor_get_opacity (child) > 0)
        return TRUE;
      if (shown (child, type_name))
        return TRUE;
    }
  return FALSE;
}

/* The app switcher, once its popup delay is over */
static gboolean
switcher_shown (gpointer data)
{
  return shown (stage, "ShellAppSwitcherPopup");
}

/* The app switcher's window list */
static gboolean
window_list_shown (gpointer data)
{
  return shown (stage, "ShellThumbnailSwitcher");
}

static gboolean
window_list_gone (gpointer data)
{
  return !window_list_shown (data);
}

static gboolean
screenshot_ui_shown (gpointer data)
{
  return shown (stage, "ShellScreenshotUI");
}

static guint n_windows_before, n_windows_start;

static guint
n_windows (void)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  return g_list_length (actors);
}

static gboolean
window_closed (gpointer data)
{
  return n_windows () < n_windows_before;
}

static gboolean
no_windows (gpointer data)
{
  return n_windows () == 0;
}

static gboolean lock_screen_shown;

static void
on_lock_screen_shown (ShellScreenShield *shield)
{
  lock_screen_shown = TRUE;
}

static gboolean
shield_lock_screen_shown (gpointer data)
{
  return lock_screen_shown;
}

static gboolean
shield_unlocked (gpointer data)
{
  gboolean locked;

  g_object_get (data, "locked", &locked, NULL);
  return !locked;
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
  g_autoptr (GHashTable) recent = NULL;
  MetaWindow *focus;

  keyboard = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);
  stage = CLUTTER_ACTOR (shell_global_get_stage (global));

  shell_automation_create_test_window (640, 480, FALSE, FALSE, TRUE, TRUE);
  shell_automation_create_test_window (400, 300, TRUE, FALSE, TRUE, FALSE);
  shell_automation_create_test_window (800, 600, FALSE, TRUE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  settle ();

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
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "Escape left the overview open");
  chord (CLUTTER_KEY_a, CLUTTER_KEY_Super_L, 0);
  tap (CLUTTER_KEY_Right);
  tap (CLUTTER_KEY_Down);
  tap (CLUTTER_KEY_Escape);
  tap (CLUTTER_KEY_Escape);
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "Escape left the app grid open");

  g_debug ("tour: window switcher");
  key (CLUTTER_KEY_Alt_L, TRUE);
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  if (!shell_automation_wait_for (switcher_shown, NULL, 2000))
    return test_fail (error, "Alt+Tab showed no app switcher");
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  settle ();
  key (CLUTTER_KEY_grave, TRUE);
  key (CLUTTER_KEY_grave, FALSE);
  settle ();
  /* Into the window row and back up out of it */
  tap (CLUTTER_KEY_Down);
  if (!shell_automation_wait_for (window_list_shown, NULL, 2000))
    return test_fail (error, "Down showed no window list in the app switcher");
  tap (CLUTTER_KEY_Right);
  tap (CLUTTER_KEY_Up);
  if (!shell_automation_wait_for (window_list_gone, NULL, 2000))
    return test_fail (error, "the app switcher's window list stayed after Up");
  /* Up left the window row: releasing activates the app, so its most
   * recent window, not the one Right had picked */
  recent = most_recent_windows ();
  key (CLUTTER_KEY_Alt_L, FALSE);
  settle ();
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
  if (!shell_automation_wait_for (switcher_shown, NULL, 2000))
    return test_fail (error, "Alt+Tab showed no app switcher the second time");
  key (CLUTTER_KEY_Down, TRUE);
  key (CLUTTER_KEY_Down, FALSE);
  if (!shell_automation_wait_for (window_list_shown, NULL, 2000))
    return test_fail (error, "Down showed no window list to close windows from");
  n_windows_start = n_windows ();
  for (int i = 0; i < 2; i++)
    {
      /* Closing is a round trip to the test window's process */
      n_windows_before = n_windows ();
      key (CLUTTER_KEY_w, TRUE);
      key (CLUTTER_KEY_w, FALSE);
      if (!shell_automation_wait_for (window_closed, NULL, 2000))
        return test_fail (error, "W in the window list closed no window (press %d)", i + 1);
    }
  if (n_windows () != n_windows_start - 2)
    return test_fail (error, "two presses of W closed %u windows, not 2", n_windows_start - n_windows ());
  key (CLUTTER_KEY_Alt_L, FALSE);
  settle ();

  /* The helper quits after 30 s without a call: close its windows now */
  g_debug ("tour: closing windows");
  shell_automation_destroy_test_windows ();
  if (!shell_automation_wait_for (no_windows, NULL, 5000))
    return test_fail (error, "the test windows stayed after the helper closed them");

  g_debug ("tour: run dialog");
  chord (CLUTTER_KEY_F2, CLUTTER_KEY_Alt_L, 0);
  type ("xyz");
  tap (CLUTTER_KEY_Tab);
  tap (CLUTTER_KEY_Escape);

  g_debug ("tour: screenshot UI");
  tap (CLUTTER_KEY_Print);
  if (!shell_automation_wait_for (screenshot_ui_shown, NULL, 2000))
    return test_fail (error, "Print showed no screenshot UI");
  tap (CLUTTER_KEY_v);
  tap (CLUTTER_KEY_s);
  tap (CLUTTER_KEY_w);
  tap (CLUTTER_KEY_Escape);

  g_debug ("tour: notifications and calendar");
  for (int i = 0; i < 4; i++)
    {
      g_autofree char *title = g_strdup_printf ("Notification %d", i);
      notify (title, "A body long enough to wrap onto a second line in the banner and the list");
      settle ();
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
  tap (CLUTTER_KEY_Escape);

  g_debug ("tour: lock screen");
  /* No screen shield without logind's session (the headless run) */
  if (shield)
    {
      gulong shown_id = g_signal_connect (shield, "lock-screen-shown",
                                          G_CALLBACK (on_lock_screen_shown), NULL);

      shell_screen_shield_lock (shield, TRUE);
      if (!shell_automation_wait_for (shield_lock_screen_shown, NULL, 5000))
        {
          g_signal_handler_disconnect (shield, shown_id);
          return test_fail (error, "locking showed no lock screen");
        }
      g_signal_handler_disconnect (shield, shown_id);
      tap (CLUTTER_KEY_space);
      type ("wrong");
      tap (CLUTTER_KEY_Escape);
      shell_screen_shield_deactivate (shield, FALSE);
      if (!shell_automation_wait_for (shield_unlocked, shield, 5000))
        return test_fail (error, "the screen stayed locked after deactivating the shield");
    }

  tap (CLUTTER_KEY_Super_L);
  tap (CLUTTER_KEY_Super_L);
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "Super twice left the overview open");

  g_clear_object (&keyboard);
  if (leisure_stuck)
    return test_fail (error, "the shell never went idle within 5 s after a step");
  return TRUE;
}
