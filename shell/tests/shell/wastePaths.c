/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The waste check's daily paths (nix/tests/waste.nix): overview open and
 * close, app grid open and close, an Alt+Tab cycle, a workspace switch and
 * back, quick settings open and close, a notification shown and dismissed,
 * an app pinned to the dash and unpinned with the app grid open, and a file
 * that holds no app written into ~/.config, which GLib's app info monitor
 * reports as apps changing (as it does a Nix profile switch).
 * Each path runs once to build what's lazy, then once in its own window,
 * which counts what one more time costs: allocations on the main thread,
 * objects by type (StThemeNode, CoglOffscreen among them), actors allocated
 * and painted, frames, D-Bus calls. Each ends once the shell is at leisure
 * after the path's own timers (the workspace popup's 600 ms) have run.
 * Nothing else may land in a window, or its counts wobble from run to run:
 * the paths start after startup's tail (a minute after leisure), the perf
 * log's statistics timer is off, and no window spans a minute boundary,
 * where the clocks tick and redraw.
 *
 * A fake session manager answers quick settings' power off, restart and
 * suspend availability from before the paths, as in a real session, and
 * after them the module checks that cache (shell-system-actions.c): asked
 * once, then again only after polkit's Changed, logind's SessionNew or a
 * BlockInhibited change, or a new session manager, never after an idle hint
 * or a reopen. Fake logind and polkit names are owned only for that. */
#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>

#include "shell-app-cache-private.h"
#include "shell-app-favorites.h"
#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-main.h"
#include "shell-message-tray.h"
#include "shell-notification.h"
#include "shell-overview.h"
#include "shell-panel-button.h"
#include "shell-perf-log.h"
#include "shell-system-actions.h"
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
static MetaWindow *front;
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

/* Alt+Tab to the switcher, Tab once more, release: both test windows are one
 * app's, so the switcher cycles back to the app already focused and the
 * scene stays as it was */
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

/* The fake session manager's, logind's and polkit's connections */
static GDBusConnection *session_manager, *session_manager_next, *logind, *polkit;
static guint capability_calls;
/* What CanShutdown answers, in gnome-session's availability enum: 3 is
 * available, 0 unavailable; CanReboot and CanSuspend always answer 3 */
static guint32 can_shutdown_answer = 3;

static void
on_session_manager_call (GDBusConnection       *connection,
                         const char            *sender,
                         const char            *object_path,
                         const char            *interface_name,
                         const char            *method_name,
                         GVariant              *parameters,
                         GDBusMethodInvocation *invocation,
                         gpointer               user_data)
{
  capability_calls++;
  g_dbus_method_invocation_return_value (invocation,
                                         g_variant_new ("(u)", g_str_equal (method_name, "CanShutdown")
                                                                 ? can_shutdown_answer : 3));
}

static const GDBusInterfaceVTable session_manager_vtable = { on_session_manager_call };

static const char session_manager_xml[] =
  "<node><interface name='org.gnome.SessionManager'>"
  "<method name='CanShutdown'><arg type='u' direction='out'/></method>"
  "<method name='CanReboot'><arg type='u' direction='out'/></method>"
  "<method name='CanSuspend'><arg type='u' direction='out'/></method>"
  "</interface></node>";

/* A connection of its own owning @name, as the service would */
static GDBusConnection *
own_name (GBusType bus, const char *name, guint32 flags, GError **error)
{
  g_autofree char *address = g_dbus_address_get_for_bus_sync (bus, NULL, error);
  g_autoptr (GDBusConnection) connection = NULL;
  g_autoptr (GVariant) reply = NULL;
  guint32 result;

  if (!address)
    return NULL;
  connection = g_dbus_connection_new_for_address_sync (address,
                                                       G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                       G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                       NULL, NULL, error);
  if (!connection)
    return NULL;
  if (g_str_equal (name, "org.gnome.SessionManager"))
    {
      g_autoptr (GDBusNodeInfo) node = g_dbus_node_info_new_for_xml (session_manager_xml, error);

      if (!node ||
          !g_dbus_connection_register_object (connection, "/org/gnome/SessionManager", node->interfaces[0],
                                              &session_manager_vtable, NULL, NULL, error))
        return NULL;
    }
  reply = g_dbus_connection_call_sync (connection, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                       "org.freedesktop.DBus", "RequestName",
                                       g_variant_new ("(su)", name, flags), G_VARIANT_TYPE ("(u)"),
                                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, error);
  if (!reply)
    return NULL;
  g_variant_get (reply, "(u)", &result);
  if (result != 1 /* DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER */)
    {
      g_set_error (error, TEST_ERROR, 0, "%s: RequestName answered %u", name, result);
      return NULL;
    }
  return g_steal_pointer (&connection);
}

static gboolean
emit (GDBusConnection *connection, const char *path, const char *interface_name,
      const char *signal_name, GVariant *parameters, GError **error)
{
  return g_dbus_connection_emit_signal (connection, NULL, path, interface_name, signal_name,
                                        parameters, error) &&
         g_dbus_connection_flush_sync (connection, NULL, error);
}

static gboolean
calls_reached (gpointer data)
{
  return capability_calls >= GPOINTER_TO_UINT (data);
}

/* Shows quick settings' system items as an open does after @what, and
 * expects @expected availability calls from it */
static gboolean
expect_asked (const char *what, guint expected, GError **error)
{
  guint before;

  /* The change reaches the shell through the bus */
  shell_automation_sleep (500);
  before = capability_calls;
  shell_system_actions_force_update (shell_system_actions_get_default ());
  shell_automation_wait_for (calls_reached, GUINT_TO_POINTER (before + MAX (expected, 1)), 3000);
  shell_automation_sleep (500);
  if (capability_calls - before != expected)
    return test_fail (error, "quick settings asked the session manager %u times after %s, not %u",
                      capability_calls - before, what, expected);
  return TRUE;
}

static gboolean
expect_power_off (gboolean expected, const char *what, GError **error)
{
  gboolean can_power_off;

  g_object_get (shell_system_actions_get_default (), "can-power-off", &can_power_off, NULL);
  if (can_power_off != expected)
    return test_fail (error, "power off is %s after %s", can_power_off ? "offered" : "not offered", what);
  return TRUE;
}

static GVariant *
logind_changed (const char *property, GVariant *value)
{
  GVariantBuilder changed;

  g_variant_builder_init (&changed, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&changed, "{sv}", property, value);
  return g_variant_new ("(sa{sv}as)", "org.freedesktop.login1.Manager", &changed, NULL);
}

static gboolean
availability_cache (GError **error)
{
  /* Asked once, by the quick settings path's first open, since the session
   * manager came */
  test_expect_equal (error, capability_calls, 3, "availability calls over the paths");
  if (!expect_asked ("nothing changed", 0, error) ||
      !expect_power_off (TRUE, "an available answer", error))
    return FALSE;

  if (!(logind = own_name (G_BUS_TYPE_SYSTEM, "org.freedesktop.login1", 0, error)) ||
      !(polkit = own_name (G_BUS_TYPE_SYSTEM, "org.freedesktop.PolicyKit1", 0, error)))
    return FALSE;
  /* The shell may react to their names appearing: settled before counting */
  settle ();
  if (!expect_asked ("logind and polkit came", 0, error))
    return FALSE;

  if (!emit (polkit, "/org/freedesktop/PolicyKit1/Authority", "org.freedesktop.PolicyKit1.Authority",
             "Changed", NULL, error) ||
      !expect_asked ("polkit's Changed", 3, error))
    return FALSE;
  /* A changed answer reaches the menu */
  can_shutdown_answer = 0;
  if (!emit (polkit, "/org/freedesktop/PolicyKit1/Authority", "org.freedesktop.PolicyKit1.Authority",
             "Changed", NULL, error) ||
      !expect_asked ("polkit's Changed taking power off away", 3, error) ||
      !expect_power_off (FALSE, "power off became unavailable", error))
    return FALSE;
  if (!emit (logind, "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "SessionNew",
             g_variant_new ("(so)", "c2", "/org/freedesktop/login1/session/c2"), error) ||
      !expect_asked ("logind's SessionNew", 3, error))
    return FALSE;
  can_shutdown_answer = 3;
  if (!emit (logind, "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "SessionRemoved",
             g_variant_new ("(so)", "c2", "/org/freedesktop/login1/session/c2"), error) ||
      !expect_asked ("logind's SessionRemoved", 3, error) ||
      !expect_power_off (TRUE, "power off became available again", error))
    return FALSE;
  if (!emit (logind, "/org/freedesktop/login1", "org.freedesktop.DBus.Properties", "PropertiesChanged",
             logind_changed ("BlockInhibited", g_variant_new_string ("shutdown:sleep")), error) ||
      !expect_asked ("a BlockInhibited change", 3, error))
    return FALSE;
  if (!emit (logind, "/org/freedesktop/login1", "org.freedesktop.DBus.Properties", "PropertiesChanged",
             logind_changed ("IdleHint", g_variant_new_boolean (TRUE)), error) ||
      !expect_asked ("an IdleHint change", 0, error))
    return FALSE;

  /* A session manager restart: another owner takes the name over */
  if (!(session_manager_next = own_name (G_BUS_TYPE_SESSION, "org.gnome.SessionManager",
                                         2 /* DBUS_NAME_FLAG_REPLACE_EXISTING */, error)) ||
      !expect_asked ("a new session manager", 3, error))
    return FALSE;
  return TRUE;
}

/* The scene every path is counted on: the 400x300 window focused and above
 * the 640x480 one it sits inside, so both are drawn. The helper's windows map
 * in whichever order their first frames land, and the last mapped is focused
 * and on top; with the larger on top the smaller is wholly covered and culled
 * from each frame, a surface's paint less per frame (Alt+Tab 40 Cogl
 * pipelines less, workspace switch 20, each path some): which order a run got
 * set its counts. */
static gboolean
scene_holds (gpointer data)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
  GList *top = g_list_last (actors);

  return meta_display_get_focus_window (display) == front &&
         top && meta_window_actor_get_meta_window (top->data) == front;
}

static gboolean
set_scene (GError **error)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
  int narrowest = G_MAXINT;

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);
      MtkRectangle rect;

      if (!window || meta_window_get_window_type (window) != META_WINDOW_NORMAL)
        continue;
      meta_window_get_frame_rect (window, &rect);
      if (rect.width < narrowest)
        {
          narrowest = rect.width;
          front = window;
        }
    }
  if (!front)
    return test_fail (error, "no test window to bring to the front");
  meta_window_activate (front, meta_display_get_current_time_roundtrip (display));
  if (!shell_automation_wait_for (scene_holds, NULL, 5000))
    return test_fail (error, "the smaller test window didn't come to the front");
  return TRUE;
}

/* Waits past the next minute boundary when a window could reach it */
#define FAVORITES_KEY "favorite-apps"
/* GLib's monitor, then the app cache's five seconds of coalescing */
#define APP_UPDATE_MS 10000

static gboolean
favorites_are (gpointer data)
{
  g_auto (GStrv) ids = g_settings_get_strv (shell_global_get_settings (shell_global_get ()), FAVORITES_KEY);

  return g_strv_length (ids) == GPOINTER_TO_UINT (data);
}

/* With the app grid open, the first app in it pinned to the dash, then
 * unpinned: the grid gives up its icon and takes it back */
static gboolean
favorite (GError **error)
{
  GSettings *settings = shell_global_get_settings (shell_global_get ());
  ShellAppFavorites *favorites = shell_app_favorites_get_default ();
  g_auto (GStrv) before = g_settings_get_strv (settings, FAVORITES_KEY);
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();
  g_auto (GStrv) after = NULL;
  const char *app_id = NULL;
  guint n = g_strv_length (before);

  for (GList *l = shell_app_system_get_installed (shell_app_system_get_default ()); l && !app_id; l = l->next)
    {
      const char *id = g_app_info_get_id (l->data);

      if (g_app_info_should_show (l->data) && !shell_app_favorites_is_favorite (favorites, id) &&
          shell_app_system_lookup_app (shell_app_system_get_default (), id))
        app_id = id;
    }
  if (!app_id)
    return test_fail (error, "no app to pin");

  shell_overview_show_apps (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_visible, NULL, 5000))
    return test_fail (error, "the app grid didn't open");
  settle ();

  g_strv_builder_addv (builder, (const char **) before);
  g_strv_builder_add (builder, app_id);
  after = g_strv_builder_end (builder);
  g_settings_set_strv (settings, FAVORITES_KEY, (const char * const *) after);
  if (!shell_automation_wait_for (favorites_are, GUINT_TO_POINTER (n + 1), 5000) ||
      !shell_app_favorites_is_favorite (favorites, app_id))
    return test_fail (error, "%s wasn't pinned", app_id);
  settle ();
  g_settings_set_strv (settings, FAVORITES_KEY, (const char * const *) before);
  if (!shell_automation_wait_for (favorites_are, GUINT_TO_POINTER (n), 5000))
    return test_fail (error, "%s wasn't unpinned", app_id);
  settle ();

  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the app grid didn't close");
  settle ();
  return TRUE;
}

static gboolean
app_cache_updated_since (gpointer data)
{
  return shell_app_cache_get_n_updates (shell_app_cache_get_default ()) > GPOINTER_TO_UINT (data);
}

/* A file that holds no app, written into ~/.config: GLib's monitor reports
 * apps changing, and the cache reads them again and finds none did */
static gboolean
app_info_unchanged (GError **error)
{
  g_autofree char *path = g_build_filename (g_get_user_config_dir (), "nitronic-waste-test", NULL);
  guint updates = shell_app_cache_get_n_updates (shell_app_cache_get_default ());
  g_autofree char *contents = g_strdup_printf ("%u\n", updates);

  if (!g_file_set_contents (path, contents, -1, error))
    return FALSE;
  if (!shell_automation_wait_for (app_cache_updated_since, GUINT_TO_POINTER (updates), APP_UPDATE_MS))
    return test_fail (error, "the app cache never read the apps again after a write to %s", path);
  settle ();
  return TRUE;
}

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
  { "favorite", favorite },
  { "app-info-unchanged", app_info_unchanged },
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
  if (!set_scene (error))
    return FALSE;
  /* The session manager comes before the rest, so its arrival is settled */
  session_manager = own_name (G_BUS_TYPE_SESSION, "org.gnome.SessionManager",
                              1 /* DBUS_NAME_FLAG_ALLOW_REPLACEMENT */, error);
  if (!session_manager)
    return FALSE;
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
      if (!scene_holds (NULL))
        return test_fail (error, "%s: the smaller test window isn't focused on top", paths[i].name);
      frames = 0;
      waste_begin (paths[i].name);
      if (!paths[i].run (error))
        return FALSE;
      waste_set ("frames", frames);
      waste_end (paths[i].name);
    }

  if (!availability_cache (error))
    return FALSE;

  shell_automation_destroy_test_windows ();
  g_clear_object (&session_manager_next);
  g_clear_object (&session_manager);
  g_clear_object (&logind);
  g_clear_object (&polkit);
  return TRUE;
}
