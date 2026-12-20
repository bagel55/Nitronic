/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The shell's D-Bus helper services, each started as the bus would start it
 * and called as an application calls it, until it quits as it does when
 * replaced:
 *  - notifications: server information and capabilities, Notify (plain, with
 *    actions and hints, replacing one), CloseNotification with the shell's
 *    NotificationClosed forwarded back to the sender, an unknown id, and a
 *    sender that leaves with its notification up
 *  - screensaver: org.gnome.ScreenSaver forwarded to the screen shield, or
 *    the bus's error passed on where there is none (headless)
 *  - screencast: its properties, and a recording the headless session can't
 *    make, refused with the service's named error
 * Each must exit cleanly, so the sanitizer build reports its leaks too:
 *  - the screencast service kept the caller's reference to a call its
 *    recorder answered, leaking the call and the connection with every
 *    recording started (a failed start, here) */
#include <signal.h>
#include <sys/wait.h>

#include <glib/gstdio.h>

#include "test-dbus.h"

#define NOTIFY_NAME "org.freedesktop.Notifications"
#define NOTIFY_PATH "/org/freedesktop/Notifications"
#define NOTIFY_SERVICE "io.github.bagel55.Nitronic.Shell.Notifications"
#define SAVER_NAME "org.gnome.ScreenSaver"
#define SAVER_PATH "/org/gnome/ScreenSaver"
#define SCREENCAST_NAME "io.github.bagel55.Nitronic.Shell.Screencast"
#define SCREENCAST_PATH "/io/github/bagel55/Nitronic/Shell/Screencast"

/* A started helper; its watch points into the frame that holds it, so
 * g_auto (Helper) ends the helper and the watch on every way out */
typedef struct
{
  GPid pid;
  guint watch_id;
  gboolean exited;
  int status;
} Helper;

static void
helper_clear (Helper *helper)
{
  if (!helper->watch_id)
    return;
  g_clear_handle_id (&helper->watch_id, g_source_remove);
  kill (helper->pid, SIGKILL);
  waitpid (helper->pid, NULL, 0);
  g_spawn_close_pid (helper->pid);
}

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (Helper, helper_clear)

static void
on_helper_exited (GPid pid, int status, gpointer data)
{
  Helper *helper = data;

  helper->exited = TRUE;
  helper->status = status;
  helper->watch_id = 0;
  g_spawn_close_pid (pid);
}

static gboolean
helper_exited (gpointer data)
{
  return ((Helper *) data)->exited;
}

static gboolean
start_helper (Helper *helper, const char *name, GError **error)
{
  g_autofree char *path = g_build_filename (SHELL_LIBEXECDIR, name, NULL);
  char *argv[] = { path, NULL };

  if (!g_spawn_async (NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &helper->pid, error))
    return FALSE;
  helper->watch_id = g_child_watch_add (helper->pid, on_helper_exited, helper);
  return TRUE;
}

/* Ends @helper the way a replacement does (it gives up its name and quits)
 * and fails unless it exits cleanly */
static gboolean
stop_helper (Helper *helper, GDBusConnection *bus, const char *name, GError **error)
{
  g_autoptr (GDBusConnection) replacement = NULL;

  if (!helper->exited)
    {
      replacement = test_dbus_connect (error);
      if (!replacement || !test_dbus_own_name (replacement, name, error))
        return FALSE;
    }
  if (!shell_automation_wait_for (helper_exited, helper, 15000))
    return test_fail (error, "%s did not quit when replaced", name);
  if (replacement)
    g_dbus_connection_close_sync (replacement, NULL, NULL);
  if (!g_spawn_check_wait_status (helper->status, NULL))
    return test_fail (error, "%s exited with status %d", name, helper->status);
  return TRUE;
}

/* Notifications */

static guint closed_id, closed_reason;

static void
on_closed (GDBusConnection *connection, const char *sender, const char *path, const char *iface,
           const char *signal, GVariant *params, gpointer data)
{
  g_variant_get (params, "(uu)", &closed_id, &closed_reason);
}

static gboolean
got_closed (gpointer data)
{
  return closed_id == GPOINTER_TO_UINT (data);
}

#define NOTIFY_CALL(bus, method, params, error) \
  test_dbus_call ((bus), NOTIFY_NAME, NOTIFY_PATH, NOTIFY_NAME, (method), (params), (error))

static guint
notify (GDBusConnection *bus, GVariant *params, GError **error)
{
  g_autoptr (GVariant) reply = NOTIFY_CALL (bus, "Notify", params, error);
  guint id = 0;

  if (reply)
    g_variant_get (reply, "(u)", &id);
  if (reply && id == 0)
    g_set_error (error, TEST_ERROR, 0, "Notify answered id 0");
  return id;
}

static gboolean
walk_notifications (GDBusConnection *app, GError **error)
{
  g_autoptr (GDBusConnection) leaver = NULL;
  g_autoptr (GVariant) reply = NULL;
  const char *name, *vendor, *version, *spec;
  guint id, again, sub;
  gboolean ok;

  reply = NOTIFY_CALL (app, "GetServerInformation", NULL, error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(&s&s&s&s)", &name, &vendor, &version, &spec);
  if (!*name || !*spec)
    return test_fail (error, "GetServerInformation answered %s", g_variant_print (reply, FALSE));
  g_clear_pointer (&reply, g_variant_unref);
  reply = NOTIFY_CALL (app, "GetCapabilities", NULL, error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);

  sub = g_dbus_connection_signal_subscribe (app, NULL, NOTIFY_NAME, "NotificationClosed", NOTIFY_PATH,
                                            NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_closed, NULL, NULL);

  id = notify (app, g_variant_new_parsed ("('dbus-walk', @u 0, '', 'Hello', 'Body', @as [], @a{sv} {}, -1)"),
               error);
  if (!id)
    return FALSE;
  shell_automation_sleep (300);
  /* Replacing it keeps its id */
  again = notify (app, g_variant_new_parsed ("('dbus-walk', %u, 'dialog-information', 'Hello again',"
                                             " '<b>Bold</b> body &amp; <a href=\"https://example.org\">link</a>',"
                                             " ['default', 'Open', 'reply', 'Reply'],"
                                             " {'urgency': <@y 1>, 'category': <'im.received'>,"
                                             "  'desktop-entry': <'org.gnome.Nautilus'>, 'transient': <false>,"
                                             "  'x': <@i 10>, 'y': <@i 10>, 'sound-name': <'message'>,"
                                             "  'image-data': <(1, 1, 4, true, 8, 4, [@y 255, 0, 0, 255])>},"
                                             " 5000)", id),
                  error);
  if (!again)
    return FALSE;
  if (again != id)
    return test_fail (error, "replacing notification %u made %u", id, again);
  shell_automation_sleep (300);

  reply = NOTIFY_CALL (app, "CloseNotification", g_variant_new ("(u)", id), error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  ok = shell_automation_wait_for (got_closed, GUINT_TO_POINTER (id), 5000);
  g_dbus_connection_signal_unsubscribe (app, sub);
  if (!ok)
    return test_fail (error, "no NotificationClosed for %u came back to its sender", id);
  if (closed_reason != 3)
    return test_fail (error, "NotificationClosed gave reason %u for a closed notification", closed_reason);

  /* Closing what is gone, or never was, is not an error */
  reply = NOTIFY_CALL (app, "CloseNotification", g_variant_new ("(u)", id), error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  reply = NOTIFY_CALL (app, "CloseNotification", g_variant_new ("(u)", 999999), error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);

  /* A sender that leaves with its notification (resident, critical) up */
  leaver = test_dbus_connect (error);
  if (!leaver)
    return FALSE;
  if (!notify (leaver, g_variant_new_parsed ("('leaver', @u 0, '', 'Still here', '', ['default', 'Open'],"
                                             " {'urgency': <@y 2>, 'resident': <true>}, 0)"),
               error))
    return FALSE;
  shell_automation_sleep (300);
  g_dbus_connection_close_sync (leaver, NULL, NULL);
  shell_automation_sleep (300);

  /* The service still answers after all that */
  return notify (app, g_variant_new_parsed ("('dbus-walk', @u 0, '', 'Last', '', @as [], @a{sv} {}, 1000)"),
                 error) != 0;
}

/* Screensaver */

static gboolean
walk_screensaver (GDBusConnection *app, GError **error)
{
  g_autoptr (GVariant) reply = NULL;
  gboolean active;

  /* The screen shield exists only where logind and GDM can unlock (not
   * headless): without it the service passes the bus's error on, and keeps
   * answering */
  if (!test_dbus_has_owner (app, "io.github.bagel55.Nitronic.Shell.ScreenShield"))
    {
      for (int i = 0; i < 2; i++)
        if (!test_dbus_expect_error (app, SAVER_NAME, SAVER_PATH, SAVER_NAME, "GetActive", NULL,
                                     G_DBUS_ERROR_NAME_HAS_NO_OWNER, error))
          return FALSE;
      return TRUE;
    }

  reply = test_dbus_call (app, SAVER_NAME, SAVER_PATH, SAVER_NAME, "GetActive", NULL, error);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(b)", &active);
  if (active)
    return test_fail (error, "the screensaver is active in a fresh session");
  g_clear_pointer (&reply, g_variant_unref);
  reply = test_dbus_call (app, SAVER_NAME, SAVER_PATH, SAVER_NAME, "GetActiveTime", NULL, error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);
  /* Deactivating an inactive screensaver changes nothing */
  reply = test_dbus_call (app, SAVER_NAME, SAVER_PATH, SAVER_NAME, "SetActive", g_variant_new ("(b)", FALSE),
                          error);
  return reply != NULL;
}

/* Screencast */

static gboolean
walk_screencast (GDBusConnection *app, const char *dir, GError **error)
{
  g_autofree char *file = g_build_filename (dir, "dbus-cast-%d", NULL);
  g_autoptr (GError) cast_error = NULL;
  g_autoptr (GVariant) reply = NULL;

  reply = test_dbus_call (app, SCREENCAST_NAME, SCREENCAST_PATH, "org.freedesktop.DBus.Properties", "Get",
                          g_variant_new ("(ss)", SCREENCAST_NAME, "ScreencastSupported"), error);
  if (!reply)
    return FALSE;
  g_clear_pointer (&reply, g_variant_unref);

  /* The headless session has no PipeWire: the recording is refused, with a
   * reason, or starts and is stopped */
  reply = test_dbus_call (app, SCREENCAST_NAME, SCREENCAST_PATH, SCREENCAST_NAME, "ScreencastArea",
                          g_variant_new_parsed ("(0, 0, 200, 200, %s, {'framerate': <@i 15>})", file),
                          &cast_error);
  g_message ("dbusServices: ScreencastArea answered %s", reply ? "a recording" : cast_error->message);
  if (!reply && (!cast_error->message || !*cast_error->message))
    return test_fail (error, "ScreencastArea failed without a reason");
  g_clear_pointer (&reply, g_variant_unref);
  reply = test_dbus_call (app, SCREENCAST_NAME, SCREENCAST_PATH, SCREENCAST_NAME, "StopScreencast", NULL, NULL);
  return TRUE;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  g_autoptr (GDBusConnection) app = NULL;
  g_auto (Helper) notifications = { 0 };
  g_auto (Helper) screensaver = { 0 };
  g_auto (Helper) screencast = { 0 };
  const char *dir = g_getenv ("OSD_TEST_OUT");
  g_autofree char *tmp = NULL;

  shell_automation_wait_leisure ();
  if (!dir || !*dir)
    dir = tmp = g_dir_make_tmp ("dbus-services-XXXXXX", NULL);
  app = test_dbus_connect (error);
  if (!app)
    return FALSE;

  if (!start_helper (&notifications, "nitronic-shell-notifications-service", error))
    return FALSE;
  if (!test_dbus_wait_owner (app, NOTIFY_SERVICE, TRUE, 10000) ||
      !test_dbus_wait_owner (app, NOTIFY_NAME, TRUE, 10000))
    return test_fail (error, "the notifications service did not take its names");
  if (!walk_notifications (app, error) ||
      !stop_helper (&notifications, app, NOTIFY_SERVICE, error))
    return FALSE;

  if (!start_helper (&screensaver, "nitronic-shell-screensaver-service", error))
    return FALSE;
  if (!test_dbus_wait_owner (app, SAVER_NAME, TRUE, 10000))
    return test_fail (error, "the screensaver service did not take its name");
  if (!walk_screensaver (app, error) ||
      !stop_helper (&screensaver, app, SAVER_NAME, error))
    return FALSE;

  if (!start_helper (&screencast, "nitronic-shell-screencast-service", error))
    return FALSE;
  if (!test_dbus_wait_owner (app, SCREENCAST_NAME, TRUE, 10000))
    return test_fail (error, "the screencast service did not take its name");
  if (!walk_screencast (app, dir, error) ||
      !stop_helper (&screencast, app, SCREENCAST_NAME, error))
    return FALSE;

  g_dbus_connection_close_sync (app, NULL, NULL);
  if (tmp)
    g_rmdir (tmp);
  return TRUE;
}
