/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The waste check's daily paths (nix/tests/waste.nix): overview open and
 * close, app grid open and close, an Alt+Tab cycle, a workspace switch and
 * back, quick settings open and close, a notification shown and dismissed.
 * Each path runs once to build what's lazy, then once in its own window,
 * which counts what one more time costs: allocations on the main thread,
 * objects by type (StThemeNode, CoglOffscreen among them), actors allocated
 * and painted, frames, D-Bus calls. Each ends once the shell is at leisure
 * after the path's own timers (the workspace popup's 600 ms) have run.
 * Nothing else may land in a window, or its counts wobble from run to run:
 * the paths start after startup's tail (a minute after leisure), the perf
 * log's statistics timer is off, and no window spans a minute boundary,
 * where the clocks tick and redraw. */
#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/meta-workspace-manager.h>

#include "shell-global.h"
#include "shell-main.h"
#include "shell-message-tray.h"
#include "shell-notification.h"
#include "shell-overview.h"
#include "shell-panel-button.h"
#include "shell-perf-log.h"
#include "test-util.h"
#include "waste-counters.h"

/* Virtual keys land through the backend's input thread (tour.c) */
#define KEY_LANDING_MS 100
/* Outlasts the timers a path leaves behind */
#define TAIL_MS 1000
/* Startup's tail: deferred work at 20 s, the app cache's update, icon rescans */
#define REST_MS (60 * 1000)
/* Longer than any path's window */
#define WINDOW_MAX_S 15

static ClutterVirtualInputDevice *keyboard;
static ClutterActor *stage;
static gint64 frames;

static void
on_after_paint (ClutterStage *s, ClutterStageView *view, ClutterFrame *frame, gpointer data)
{
  frames++;
}

static void
key (guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (KEY_LANDING_MS);
}

static void
settle (void)
{
  shell_automation_sleep (TAIL_MS);
  shell_automation_wait_leisure ();
}

/* Whether an actor of the type named @type_name is on screen */
static gboolean
shown (ClutterActor *actor, const char *type_name)
{
  GType type = g_type_from_name (type_name);

  for (ClutterActor *child = clutter_actor_get_first_child (actor); child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (type && G_TYPE_CHECK_INSTANCE_TYPE (child, type) &&
          clutter_actor_is_mapped (child) && clutter_actor_get_opacity (child) > 0)
        return TRUE;
      if (shown (child, type_name))
        return TRUE;
    }
  return FALSE;
}

static gboolean
switcher_shown (gpointer data)
{
  return shown (stage, "ShellAppSwitcherPopup");
}

static gboolean
overview_visible (gpointer data)
{
  return shell_overview_get_visible (shell_overview_get_default ());
}

static gboolean
overview_hidden (gpointer data)
{
  return !overview_visible (data);
}

static gboolean
banner_shown (gpointer data)
{
  ClutterActor *bin = shell_message_tray_get_banner_bin (shell_main_get_message_tray ());
  ClutterActor *child = clutter_actor_get_first_child (bin);

  return child && clutter_actor_is_mapped (child);
}

static gboolean
banner_gone (gpointer data)
{
  return !banner_shown (data);
}

static gboolean
overview (GError **error)
{
  shell_overview_show (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_visible, NULL, 5000))
    return test_fail (error, "the overview didn't open");
  settle ();
  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview didn't close");
  settle ();
  return TRUE;
}

static gboolean
app_grid (GError **error)
{
  shell_overview_show_apps (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_visible, NULL, 5000))
    return test_fail (error, "the app grid didn't open");
  settle ();
  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the app grid didn't close");
  settle ();
  return TRUE;
}

/* Alt+Tab to the switcher, Tab once more, release: the other window is focused */
static gboolean
alt_tab (GError **error)
{
  key (CLUTTER_KEY_Alt_L, TRUE);
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  if (!shell_automation_wait_for (switcher_shown, NULL, 2000))
    return test_fail (error, "Alt+Tab showed no app switcher");
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  key (CLUTTER_KEY_Alt_L, FALSE);
  settle ();
  return TRUE;
}

static gboolean
workspace_switch (GError **error)
{
  MetaWorkspaceManager *manager =
    meta_display_get_workspace_manager (shell_global_get_display (shell_global_get ()));

  key (CLUTTER_KEY_Super_L, TRUE);
  key (CLUTTER_KEY_Page_Down, TRUE);
  key (CLUTTER_KEY_Page_Down, FALSE);
  key (CLUTTER_KEY_Super_L, FALSE);
  settle ();
  if (meta_workspace_manager_get_active_workspace_index (manager) != 1)
    return test_fail (error, "Super+Page Down didn't switch to the second workspace");
  key (CLUTTER_KEY_Super_L, TRUE);
  key (CLUTTER_KEY_Page_Up, TRUE);
  key (CLUTTER_KEY_Page_Up, FALSE);
  key (CLUTTER_KEY_Super_L, FALSE);
  settle ();
  if (meta_workspace_manager_get_active_workspace_index (manager) != 0)
    return test_fail (error, "Super+Page Up didn't switch back");
  return TRUE;
}

static gboolean
quick_settings (GError **error)
{
  ClutterActor *indicator = shell_panel_get_indicator (shell_main_get_panel (), "quickSettings");
  ShellPopupMenuBase *menu = indicator && SHELL_IS_PANEL_BUTTON (indicator)
    ? shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator))
    : NULL;

  if (!menu)
    return test_fail (error, "the panel has no quick settings menu");
  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FULL);
  settle ();
  shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
  settle ();
  return TRUE;
}

static gboolean
notification (GError **error)
{
  ShellNotificationSource *source =
    shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  g_autoptr (ShellNotification) n = g_object_new (SHELL_TYPE_NOTIFICATION,
                                                  "source", source,
                                                  "title", "Waste",
                                                  "body", "A body long enough to wrap onto a second line in the banner",
                                                  NULL);

  shell_notification_source_add_notification (source, n);
  if (!shell_automation_wait_for (banner_shown, NULL, 5000))
    return test_fail (error, "the notification showed no banner");
  settle ();
  shell_notification_destroy (n, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
  if (!shell_automation_wait_for (banner_gone, NULL, 5000))
    return test_fail (error, "the dismissed notification's banner stayed");
  settle ();
  return TRUE;
}

/* Waits past the next minute boundary when a window could reach it */
static void
avoid_minute_tick (void)
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  int second = g_date_time_get_second (now);

  if (second > 60 - WINDOW_MAX_S)
    shell_automation_sleep ((61 - second) * 1000);
}

typedef struct
{
  const char *name;
  gboolean (*run) (GError **error);
} Path;

static const Path paths[] = {
  { "overview", overview },
  { "app-grid", app_grid },
  { "alt-tab", alt_tab },
  { "workspace-switch", workspace_switch },
  { "quick-settings", quick_settings },
  { "notification", notification },
};

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterSeat *seat;

  stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  seat = clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (stage)));
  keyboard = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);
  g_signal_connect (stage, "after-paint", G_CALLBACK (on_after_paint), NULL);

  /* A headless session starts in the overview */
  shell_overview_hide (shell_overview_get_default ());
  shell_automation_wait_for (overview_hidden, NULL, 5000);
  shell_perf_log_set_enabled (shell_perf_log_get_default (), FALSE);
  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, FALSE);
  shell_automation_create_test_window (400, 300, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  /* The test windows' helper quits 30 s after its last call, taking its
   * windows: a call every 20 s of the rest, and one before each path */
  for (int rested = 0; rested < REST_MS; rested += 20000)
    {
      shell_automation_sleep (20000);
      shell_automation_wait_test_windows ();
    }
  settle ();

  for (guint i = 0; i < G_N_ELEMENTS (paths); i++)
    {
      shell_automation_wait_test_windows ();
      if (!paths[i].run (error))
        return FALSE;
      avoid_minute_tick ();
      shell_automation_wait_test_windows ();
      settle ();
      frames = 0;
      waste_begin (paths[i].name);
      if (!paths[i].run (error))
        return FALSE;
      waste_set ("frames", frames);
      waste_end (paths[i].name);
    }

  shell_automation_destroy_test_windows ();
  return TRUE;
}
