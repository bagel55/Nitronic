/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The shell's own D-Bus API, called as Settings, the media keys daemon and
 * the portal call it, from a connection of their own: org.gnome.Shell
 * (Eval refusing, properties, the overview, OSDs, monitor labels, accelerator
 * grabs with a key that fires one, and a grabber that leaves without
 * ungrabbing), org.gnome.Shell.Screenshot (files, memory, areas, the flash,
 * and the pickers cancelled by Escape, one after its caller left), the
 * introspection service, and the screen shield's org.gnome.ScreenSaver where
 * it exists (not headless: it needs logind and GDM).
 * A caller that owns none of the allowed names is refused each time.
 * Run under the sanitizer build, a use-after-free or leak on any of these
 * paths fails at its line; on the owner's desktop it would log them out.
 * Faults it found:
 *  - org.gnome.Shell.Screenshot not served at all (the portal's screenshots
 *    and color picker had no one to answer)
 *  - an OSD with a level, shown with animations off, made a zero-length
 *    timeline (a Clutter critical, fatal in tests)
 *  - each color pick leaked its pixel, ShellScreenshot having no finalize */
#include <clutter/clutter.h>
#include <glib/gstdio.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>

#include "shell-action-modes.h"
#include "shell-global.h"
#include "shell-overview.h"
#include "test-dbus.h"

#define SHELL_NAME "org.gnome.Shell"
#define SHELL_PATH "/org/gnome/Shell"
#define SCREENSHOT_NAME "org.gnome.Shell.Screenshot"
#define SCREENSHOT_PATH "/org/gnome/Shell/Screenshot"
#define INTROSPECT_NAME "io.github.bagel55.Nitronic.Shell.Introspect"
#define INTROSPECT_PATH "/io/github/bagel55/Nitronic/Shell/Introspect"
#define SHIELD_NAME "io.github.bagel55.Nitronic.Shell.ScreenShield"
#define SAVER_PATH "/org/gnome/ScreenSaver"
#define SAVER_IFACE "org.gnome.ScreenSaver"

/* A name every sender checker in the shell lets through, as the portal has */
#define ALLOWED_NAME "org.freedesktop.impl.portal.desktop.nitronic"

static ClutterVirtualInputDevice *keyboard;

static void
key (guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
  /* Virtual keys land through the backend's input thread, which no main
   * loop condition sees: give each one time */
  shell_automation_sleep (100);
}

static void
tap (guint keyval)
{
  key (keyval, TRUE);
  key (keyval, FALSE);
  shell_automation_wait_leisure ();
}

static gboolean
overview_visible (gpointer data)
{
  return shell_overview_get_visible (shell_overview_get_default ()) == GPOINTER_TO_INT (data);
}

static gboolean
wait_overview (gboolean visible)
{
  return shell_automation_wait_for (overview_visible, GINT_TO_POINTER (visible), 10000);
}

/* A caller owning @name (or none), connected as its own process */
static GDBusConnection *
connect_as (const char *name, GError **error)
{
  g_autoptr (GDBusConnection) bus = test_dbus_connect (error);

  if (!bus || (name && !test_dbus_own_name (bus, name, error)))
    return NULL;
  /* The sender checkers learn the new owner from the bus's NameOwnerChanged */
  shell_automation_wait_leisure ();
  return g_steal_pointer (&bus);
}

static void
close_caller (GDBusConnection **bus)
{
  g_dbus_connection_close_sync (*bus, NULL, NULL);
  g_clear_object (bus);
  /* The shell learns it left from NameOwnerChanged */
  shell_automation_sleep (300);
}

#define SHELL_CALL(bus, method, params, error) \
  test_dbus_call ((bus), SHELL_NAME, SHELL_PATH, SHELL_NAME, (method), (params), (error))
#define SHOT_CALL(bus, method, params, error) \
  test_dbus_call ((bus), SCREENSHOT_NAME, SCREENSHOT_PATH, SCREENSHOT_NAME, (method), (params), (error))

/* org.gnome.Shell */

static guint activated_action;

static void
on_accelerator_activated (GDBusConnection *connection, const char *sender, const char *path,
                          const char *iface, const char *signal, GVariant *params, gpointer data)
{
  g_variant_get (params, "(u@a{sv})", &activated_action, NULL);
}

static gboolean
got_activated (gpointer data)
{
  return activated_action == GPOINTER_TO_UINT (data);
}

static gboolean
walk_accelerators (GDBusConnection *caller, GDBusConnection *stranger, GError **error)
{
  g_autoptr (GDBusConnection) leaver = NULL;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariantIter) iter = NULL;
  guint action, f10, f11, sub;
  gboolean ok;

  reply = SHELL_CALL (caller, "GrabAccelerator",
                      g_variant_new ("(suu)", "<Super>F9", (guint) SHELL_ACTION_MODE_ALL, 0), error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(u)", &action);
  g_clear_pointer (&reply, g_variant_unref);
  if (action == 0)
    return test_fail (error, "GrabAccelerator <Super>F9 got no action");

  /* The grabbed key reaches the grabber as AcceleratorActivated */
  sub = g_dbus_connection_signal_subscribe (caller, NULL, SHELL_NAME, "AcceleratorActivated",
                                            SHELL_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                            on_accelerator_activated, NULL, NULL);
  key (CLUTTER_KEY_Super_L, TRUE);
  tap (CLUTTER_KEY_F9);
  key (CLUTTER_KEY_Super_L, FALSE);
  ok = shell_automation_wait_for (got_activated, GUINT_TO_POINTER (action), 5000);
  g_dbus_connection_signal_unsubscribe (caller, sub);
  if (!ok)
    return test_fail (error, "<Super>F9 did not reach its grabber");

  reply = SHELL_CALL (caller, "GrabAccelerators",
                      g_variant_new_parsed ("([('<Super>F10', %u, uint32 0), ('<Super>F11', %u, uint32 0), ('not a key', %u, uint32 0)],)",
                                            (guint) SHELL_ACTION_MODE_ALL, (guint) SHELL_ACTION_MODE_ALL,
                                            (guint) SHELL_ACTION_MODE_ALL),
                      error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(au)", &iter);
  if (!g_variant_iter_next (iter, "u", &f10) || !g_variant_iter_next (iter, "u", &f11))
    return test_fail (error, "GrabAccelerators answered too few actions");
  g_clear_pointer (&reply, g_variant_unref);
  if (!f10 || !f11)
    return test_fail (error, "GrabAccelerators got no action");

  /* Only the grabber may ungrab */
  reply = SHELL_CALL (stranger, "UngrabAccelerator", g_variant_new ("(u)", action), NULL);
  if (reply)
    return test_fail (error, "a stranger reached UngrabAccelerator");
  reply = SHELL_CALL (caller, "UngrabAccelerator", g_variant_new ("(u)", action), error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(b)", &ok);
  g_clear_pointer (&reply, g_variant_unref);
  if (!ok)
    return test_fail (error, "UngrabAccelerator refused its grabber");
  reply = SHELL_CALL (caller, "UngrabAccelerators", g_variant_new_parsed ("([%u, %u],)", f10, f11), error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(b)", &ok);
  g_clear_pointer (&reply, g_variant_unref);
  if (!ok)
    return test_fail (error, "UngrabAccelerators refused its grabber");

  /* A grabber that leaves without ungrabbing: the shell drops its grabs, so
   * the key is free for the next one */
  leaver = connect_as ("io.github.bagel55.Nitronic.Daemon.MediaKeys", error);
  if (!leaver)
    return FALSE;
  reply = SHELL_CALL (leaver, "GrabAccelerators",
                      g_variant_new_parsed ("([('<Super>F12', %u, uint32 0), ('<Super>F9', %u, uint32 0)],)",
                                            (guint) SHELL_ACTION_MODE_ALL, (guint) SHELL_ACTION_MODE_ALL),
                      error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  close_caller (&leaver);
  reply = SHELL_CALL (caller, "GrabAccelerator",
                      g_variant_new ("(suu)", "<Super>F12", (guint) SHELL_ACTION_MODE_ALL, 0), error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(u)", &action);
  g_clear_pointer (&reply, g_variant_unref);
  if (action == 0)
    return test_fail (error, "<Super>F12 stayed grabbed after its grabber left");
  /* Left grabbed: the shell's teardown releases it */
  return TRUE;
}

static const char *
first_connector (void)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  MetaMonitorManager *manager = meta_backend_get_monitor_manager (backend);
  static const char * const candidates[] = { "Meta-0", "Virtual-1", "Virtual-0" };

  for (guint i = 0; i < G_N_ELEMENTS (candidates); i++)
    if (meta_monitor_manager_get_monitor_for_connector (manager, candidates[i]) >= 0)
      return candidates[i];
  return NULL;
}

static gboolean
walk_shell (GDBusConnection *caller, GDBusConnection *stranger, GError **error)
{
  g_autoptr (GDBusConnection) labeler = NULL;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariant) value = NULL;
  const char *connector = first_connector ();
  const char *text;
  gboolean ok;

  /* Eval stays for callers and always refuses, whoever asks */
  reply = SHELL_CALL (stranger, "Eval", g_variant_new ("(s)", "1+1"), error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(b&s)", &ok, &text);
  if (ok || *text)
    return test_fail (error, "Eval answered (%d, \"%s\")", ok, text);
  g_clear_pointer (&reply, g_variant_unref);

  /* Properties anyone may read */
  reply = test_dbus_call (stranger, SHELL_NAME, SHELL_PATH, "org.freedesktop.DBus.Properties", "GetAll",
                          g_variant_new ("(s)", SHELL_NAME), error);
  if (!reply)
    return FALSE;
  value = g_variant_get_child_value (reply, 0);
  if (!g_variant_lookup (value, "Mode", "&s", &text) || !*text ||
      !g_variant_lookup (value, "ShellVersion", "&s", &text) || !*text ||
      !g_variant_lookup (value, "OverviewActive", "b", &ok))
    return test_fail (error, "GetAll answered %s", g_variant_print (value, FALSE));
  g_clear_pointer (&value, g_variant_unref);
  g_clear_pointer (&reply, g_variant_unref);

  /* A caller owning none of the allowed names is refused */
  if (!test_dbus_expect_error (stranger, SHELL_NAME, SHELL_PATH, SHELL_NAME, "FocusSearch", NULL,
                               G_DBUS_ERROR_ACCESS_DENIED, error))
    return FALSE;

  /* The overview, by property and by method */
  reply = test_dbus_call (caller, SHELL_NAME, SHELL_PATH, "org.freedesktop.DBus.Properties", "Set",
                          g_variant_new ("(ssv)", SHELL_NAME, "OverviewActive", g_variant_new_boolean (FALSE)),
                          error);
  if (!reply || !wait_overview (FALSE))
    return reply ? test_fail (error, "OverviewActive=false left the overview up") : FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  reply = test_dbus_call (caller, SHELL_NAME, SHELL_PATH, "org.freedesktop.DBus.Properties", "Set",
                          g_variant_new ("(ssv)", SHELL_NAME, "OverviewActive", g_variant_new_boolean (TRUE)),
                          error);
  if (!reply || !wait_overview (TRUE))
    return reply ? test_fail (error, "OverviewActive=true did not show the overview") : FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  /* GDBus answers a write to a read-only property with InvalidArgs */
  if (!test_dbus_expect_error (caller, SHELL_NAME, SHELL_PATH, "org.freedesktop.DBus.Properties", "Set",
                               g_variant_new ("(ssv)", SHELL_NAME, "Mode", g_variant_new_string ("user")),
                               G_DBUS_ERROR_INVALID_ARGS, error))
    return FALSE;
  shell_overview_hide (shell_overview_get_default ());
  wait_overview (FALSE);

  reply = SHELL_CALL (caller, "FocusSearch", NULL, error);
  if (!reply || !wait_overview (TRUE))
    return reply ? test_fail (error, "FocusSearch did not open the overview") : FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  shell_overview_hide (shell_overview_get_default ());
  wait_overview (FALSE);
  reply = SHELL_CALL (caller, "ShowApplications", NULL, error);
  if (!reply || !wait_overview (TRUE))
    return reply ? test_fail (error, "ShowApplications did not open the overview") : FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  if (!test_dbus_expect_error (caller, SHELL_NAME, SHELL_PATH, SHELL_NAME, "FocusApp",
                               g_variant_new ("(s)", "no-such-app.desktop"),
                               G_DBUS_ERROR_FILE_NOT_FOUND, error))
    return FALSE;
  shell_overview_hide (shell_overview_get_default ());
  wait_overview (FALSE);

  /* OSDs as the media keys daemon shows them: on all monitors, on one by
   * connector, on a connector that isn't there, with no icon */
  reply = SHELL_CALL (caller, "ShowOSD",
                      g_variant_new_parsed ("({'icon': <'audio-volume-medium-symbolic'>, 'label': <'Speakers'>,"
                                            " 'level': <0.5>, 'max_level': <1.5>},)"),
                      error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  if (connector)
    {
      reply = SHELL_CALL (caller, "ShowOSD",
                          g_variant_new_parsed ("({'icon': <'display-brightness-symbolic'>, 'level': <0.3>,"
                                                " 'connector': <%s>},)", connector),
                          error);
      if (!reply)
        return FALSE;
      g_clear_pointer (&reply, g_variant_unref);
    }
  reply = SHELL_CALL (caller, "ShowOSD",
                      g_variant_new_parsed ("({'icon': <'input-keyboard-symbolic'>, 'label': <'Caps Lock'>,"
                                            " 'connector': <'NOPE-7'>},)"),
                      error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  reply = SHELL_CALL (caller, "ShowOSD", g_variant_new_parsed ("({'label': <'no icon'>, 'level': <2.0>},)"), error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  shell_automation_wait_leisure ();

  /* Monitor labels as Settings shows them; one caller hides its own, one
   * leaves with its labels up */
  if (connector)
    {
      reply = SHELL_CALL (caller, "ShowMonitorLabels",
                          g_variant_new_parsed ("({%s: <1>, 'NOPE-7': <'2'>},)", connector), error);
      if (!reply)
        return FALSE;
      g_clear_pointer (&reply, g_variant_unref);
      shell_automation_wait_leisure ();
      reply = SHELL_CALL (caller, "HideMonitorLabels", NULL, error);
      if (!reply)
        return FALSE;
      g_clear_pointer (&reply, g_variant_unref);

      labeler = connect_as ("org.gnome.Settings", error);
      if (!labeler)
        return FALSE;
      reply = SHELL_CALL (labeler, "ShowMonitorLabels", g_variant_new_parsed ("({%s: <3>},)", connector), error);
      if (!reply)
        return FALSE;
      g_clear_pointer (&reply, g_variant_unref);
      shell_automation_wait_leisure ();
      close_caller (&labeler);
    }

  reply = SHELL_CALL (caller, "ScreenTransition", NULL, error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  shell_automation_wait_leisure ();

  return walk_accelerators (caller, stranger, error);
}

/* org.gnome.Shell.Screenshot */

static gboolean
expect_saved (GVariant *reply, const char *what, GError **error)
{
  const char *used;
  gboolean ok;

  g_variant_get (reply, "(b&s)", &ok, &used);
  if (!ok || !g_file_test (used, G_FILE_TEST_IS_REGULAR))
    return test_fail (error, "%s answered (%d, \"%s\")", what, ok, used);
  g_unlink (used);
  return TRUE;
}

static gboolean
modal_count_is (gpointer data)
{
  return shell_global_get_modal_count (shell_global_get ()) == GPOINTER_TO_UINT (data);
}

/* A picker the user cancels by Escape: the call answers with an error */
static gboolean
cancel_picker (GDBusConnection *bus, const char *method, GError **error)
{
  g_autoptr (GError) call_error = NULL;
  g_autoptr (GVariant) reply = NULL;
  ShellGlobal *global = shell_global_get ();
  guint modals = shell_global_get_modal_count (global);
  TestDBusCall *call = test_dbus_begin (bus, SCREENSHOT_NAME, SCREENSHOT_PATH, SCREENSHOT_NAME, method, NULL);

  /* The picker is up once it holds its modal */
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals + 1), 5000))
    {
      reply = test_dbus_finish (call, method, NULL);
      return test_fail (error, "%s took no modal", method);
    }
  shell_automation_wait_leisure ();
  tap (CLUTTER_KEY_Escape);
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals), 5000))
    {
      reply = test_dbus_finish (call, method, NULL);
      return test_fail (error, "Escape left the %s picker's modal up", method);
    }
  reply = test_dbus_finish (call, method, &call_error);
  if (reply && g_str_equal (method, "InteractiveScreenshot"))
    {
      gboolean ok;

      g_variant_get (reply, "(b&s)", &ok, NULL);
      return ok ? test_fail (error, "a cancelled InteractiveScreenshot answered success") : TRUE;
    }
  if (reply)
    return test_fail (error, "%s answered a cancelled pick", method);
  if (!g_error_matches (call_error, G_IO_ERROR, G_IO_ERROR_CANCELLED) &&
      !strstr (call_error->message, "cancel"))
    return test_fail (error, "a cancelled %s answered \"%s\"", method, call_error->message);
  return TRUE;
}

static gboolean
walk_screenshot (GDBusConnection *caller, GDBusConnection *stranger, const char *dir, GError **error)
{
  g_autoptr (GDBusConnection) leaver = NULL;
  g_autofree char *path = g_build_filename (dir, "dbus-shot.png", NULL);
  g_autoptr (GVariant) reply = NULL;
  TestDBusCall *first, *second;
  GVariant *r1, *r2;
  guint modals = shell_global_get_modal_count (shell_global_get ());
  gboolean ok;

  reply = SHOT_CALL (caller, "Screenshot", g_variant_new ("(bbs)", TRUE, TRUE, path), error);
  if (!reply || !expect_saved (reply, "Screenshot", error))
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);

  reply = SHOT_CALL (caller, "ScreenshotArea", g_variant_new ("(iiiibs)", 10, 20, 300, 200, TRUE, path), error);
  if (!reply || !expect_saved (reply, "ScreenshotArea", error))
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);

  /* No filename: the shot goes to memory, as for the clipboard */
  reply = SHOT_CALL (caller, "Screenshot", g_variant_new ("(bbs)", FALSE, FALSE, ""), error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);

  /* No window has focus: it fails, and says so */
  if (meta_display_get_focus_window (shell_global_get_display (shell_global_get ())))
    return test_fail (error, "a window has focus, so ScreenshotWindow can't be tested failing");
  reply = SHOT_CALL (caller, "ScreenshotWindow", g_variant_new ("(bbbs)", TRUE, FALSE, TRUE, path), error);
  if (!reply)
    return FALSE;
  {
    gboolean shot_ok;
    const char *used;

    g_variant_get (reply, "(b&s)", &shot_ok, &used);
    if (shot_ok || *used)
      return test_fail (error, "ScreenshotWindow with no focused window answered (%d, \"%s\")", shot_ok, used);
  }
  g_clear_pointer (&reply, g_variant_unref);

  reply = SHOT_CALL (caller, "ScreenshotArea", g_variant_new ("(iiiibs)", -5, 0, 100, 100, FALSE, path), NULL);
  if (reply)
    return test_fail (error, "ScreenshotArea took an area off the screen");
  reply = SHOT_CALL (caller, "FlashArea", g_variant_new ("(iiii)", 0, 0, 64, 64), error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  shell_automation_wait_leisure ();

  /* Two shots at once from one caller: the second is busy or waits, never lost */
  first = test_dbus_begin (caller, SCREENSHOT_NAME, SCREENSHOT_PATH, SCREENSHOT_NAME, "Screenshot",
                           g_variant_new ("(bbs)", FALSE, TRUE, path));
  second = test_dbus_begin (caller, SCREENSHOT_NAME, SCREENSHOT_PATH, SCREENSHOT_NAME, "Screenshot",
                            g_variant_new ("(bbs)", FALSE, FALSE, path));
  r1 = test_dbus_finish (first, "Screenshot", NULL);
  r2 = test_dbus_finish (second, "Screenshot", NULL);
  ok = r1 || r2;
  g_clear_pointer (&r1, g_variant_unref);
  g_clear_pointer (&r2, g_variant_unref);
  g_unlink (path);
  if (!ok)
    return test_fail (error, "two shots at once both failed");

  if (!test_dbus_expect_error (stranger, SCREENSHOT_NAME, SCREENSHOT_PATH, SCREENSHOT_NAME, "Screenshot",
                               g_variant_new ("(bbs)", FALSE, FALSE, path), G_DBUS_ERROR_ACCESS_DENIED, error))
    return FALSE;

  /* The pickers, each cancelled by Escape; PickColor is open to anyone */
  if (!cancel_picker (stranger, "PickColor", error) ||
      !cancel_picker (caller, "SelectArea", error) ||
      !cancel_picker (caller, "InteractiveScreenshot", error))
    return FALSE;

  /* A caller that leaves while its color pick is up */
  leaver = connect_as (NULL, error);
  if (!leaver)
    return FALSE;
  g_dbus_connection_call (leaver, SCREENSHOT_NAME, SCREENSHOT_PATH, SCREENSHOT_NAME, "PickColor", NULL, NULL,
                          G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, NULL, NULL, NULL);
  g_dbus_connection_flush_sync (leaver, NULL, NULL);
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals + 1), 5000))
    return test_fail (error, "PickColor took no modal");
  shell_automation_wait_leisure ();
  close_caller (&leaver);
  tap (CLUTTER_KEY_Escape);
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals), 5000))
    return test_fail (error, "Escape left the PickColor picker's modal up after its caller left");
  shell_automation_wait_leisure ();

  /* The service takes shots again after all that */
  reply = SHOT_CALL (caller, "Screenshot", g_variant_new ("(bbs)", FALSE, FALSE, path), error);
  if (!reply || !expect_saved (reply, "Screenshot after the pickers", error))
    return FALSE;
  return TRUE;
}

/* The introspection service and the screen shield */

static gboolean
walk_introspect_and_shield (GDBusConnection *caller, GDBusConnection *stranger, GError **error)
{
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariant) value = NULL;
  gboolean active;
  guint version;

  reply = test_dbus_call (caller, INTROSPECT_NAME, INTROSPECT_PATH, INTROSPECT_NAME,
                          "GetRunningApplications", NULL, error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  reply = test_dbus_call (caller, INTROSPECT_NAME, INTROSPECT_PATH, INTROSPECT_NAME, "GetWindows", NULL, error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  if (!test_dbus_expect_error (stranger, INTROSPECT_NAME, INTROSPECT_PATH, INTROSPECT_NAME, "GetWindows", NULL,
                               G_DBUS_ERROR_ACCESS_DENIED, error))
    return FALSE;
  reply = test_dbus_call (stranger, INTROSPECT_NAME, INTROSPECT_PATH, "org.freedesktop.DBus.Properties", "GetAll",
                          g_variant_new ("(s)", INTROSPECT_NAME), error);
  if (!reply)
    return FALSE;
  value = g_variant_get_child_value (reply, 0);
  if (!g_variant_lookup (value, "version", "u", &version) || version == 0 ||
      !g_variant_lookup (value, "ScreenSize", "(ii)", NULL, NULL) ||
      !g_variant_lookup (value, "AnimationsEnabled", "b", NULL))
    return test_fail (error, "introspection GetAll answered %s", g_variant_print (value, FALSE));
  g_clear_pointer (&reply, g_variant_unref);

  /* The shield exists only where logind and GDM can unlock: not headless */
  if (!test_dbus_has_owner (stranger, SHIELD_NAME))
    return TRUE;
  reply = test_dbus_call (stranger, SHIELD_NAME, SAVER_PATH, SAVER_IFACE, "GetActive", NULL, error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(b)", &active);
  g_clear_pointer (&reply, g_variant_unref);
  if (active)
    return test_fail (error, "the screen shield is active in a fresh session");
  reply = test_dbus_call (stranger, SHIELD_NAME, SAVER_PATH, SAVER_IFACE, "GetActiveTime", NULL, error);
  if (!reply)
    return FALSE;
  return TRUE;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterSeat *seat = clutter_backend_get_default_seat (
    clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())))));
  g_autoptr (ClutterVirtualInputDevice) device =
    clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);
  g_autoptr (GDBusConnection) caller = NULL;
  g_autoptr (GDBusConnection) stranger = NULL;
  const char *dir = g_getenv ("OSD_TEST_OUT");
  g_autofree char *tmp = NULL;
  gboolean ok;

  keyboard = device;
  shell_automation_wait_leisure ();
  if (!dir || !*dir)
    dir = tmp = g_dir_make_tmp ("dbus-shell-XXXXXX", NULL);

  caller = connect_as (ALLOWED_NAME, error);
  stranger = caller ? connect_as (NULL, error) : NULL;
  if (!stranger)
    return FALSE;

  ok = walk_shell (caller, stranger, error) &&
       walk_screenshot (caller, stranger, dir, error) &&
       walk_introspect_and_shield (caller, stranger, error);

  close_caller (&stranger);
  close_caller (&caller);
  if (tmp)
    g_rmdir (tmp);
  keyboard = NULL;
  return ok;
}
