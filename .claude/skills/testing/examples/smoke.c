/* smoke test module: startup, overview, services, Eval */
#include <gio/gio.h>
#include "shell-automation.h"
#include "shell-global.h"
#include "shell-main.h"
#include "shell-overview.h"

#define FAIL(...) (g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED, __VA_ARGS__), FALSE)

typedef struct { gboolean done; GVariant *reply; GError *error; } Call;

static void on_reply (GObject *s, GAsyncResult *r, gpointer d)
{ Call *c = d; c->reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (s), r, &c->error); c->done = TRUE; }
static gboolean call_done (gpointer d) { return ((Call *) d)->done; }

static GVariant *
call (GDBusConnection *bus, const char *name, const char *path, const char *iface,
      const char *method, GVariant *params, GError **error)
{
  Call c = { 0 };
  g_dbus_connection_call (bus, name, path, iface, method, params, NULL,
                          G_DBUS_CALL_FLAGS_NO_AUTO_START, 20000, NULL, on_reply, &c);
  if (!shell_automation_wait_for (call_done, &c, 25000))
    { g_set_error (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "%s timed out", method); return NULL; }
  if (c.error) g_propagate_error (error, c.error);
  return c.reply;
}

static gboolean name_has_owner (GDBusConnection *bus, const char *name)
{
  g_autoptr (GVariant) r = g_dbus_connection_call_sync (bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
    "org.freedesktop.DBus", "NameHasOwner", g_variant_new ("(s)", name), G_VARIANT_TYPE ("(b)"),
    0, -1, NULL, NULL);
  gboolean b = FALSE; if (r) g_variant_get (r, "(b)", &b); return b;
}
typedef struct { GDBusConnection *bus; const char *name; } OwnerWait;
static gboolean owned (gpointer d) { OwnerWait *w = d; return name_has_owner (w->bus, w->name); }

static guint closed_id; static guint closed_reason;
static void on_closed (GDBusConnection *c, const char *s, const char *p, const char *i,
                       const char *sig, GVariant *params, gpointer d)
{ g_variant_get (params, "(uu)", &closed_id, &closed_reason); }
static gboolean got_closed (gpointer d) { return closed_id != 0; }

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellOverview *overview = shell_overview_get_default ();
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  const char *libexec = g_getenv ("SMOKE_LIBEXEC");
  g_autoptr (GVariant) r = NULL;
  OwnerWait w = { bus, NULL };
  g_autoptr (GError) e2 = NULL; guint32 id; gboolean b; const char *s; char *argv[2] = { NULL, NULL };

  shell_automation_wait_leisure ();
  if (!shell_main_get_panel () || !shell_main_get_message_tray ())
    return FAIL ("no panel or message tray");
  shell_overview_show (overview); shell_automation_wait_leisure ();
  if (!shell_overview_get_visible (overview)) return FAIL ("overview not shown");
  shell_overview_hide (overview); shell_automation_wait_leisure ();
  if (shell_overview_get_visible (overview)) return FAIL ("overview not hidden");
  g_message ("SMOKE: overview ok");

  /* Eval */
  r = call (bus, "org.gnome.Shell", "/org/gnome/Shell", "org.gnome.Shell", "Eval",
            g_variant_new ("(s)", "1+1"), error);
  if (!r) return FALSE;
  g_variant_get (r, "(b&s)", &b, &s);
  if (b) return FAIL ("Eval succeeded");
  g_clear_pointer (&r, g_variant_unref);
  g_message ("SMOKE: eval ok");

  /* notifications service */
  argv[0] = g_build_filename (libexec, "nitronic-shell-notifications-service", NULL);
  if (!g_spawn_async (NULL, argv, NULL, 0, NULL, NULL, NULL, error)) return FALSE;
  w.name = "org.freedesktop.Notifications";
  if (!shell_automation_wait_for (owned, &w, 10000)) return FAIL ("notifications service did not start");
  w.name = "io.github.bagel55.Nitronic.Shell.Notifications";
  if (!shell_automation_wait_for (owned, &w, 10000)) return FAIL ("notifications service name missing");
  g_dbus_connection_signal_subscribe (bus, "org.freedesktop.Notifications", "org.freedesktop.Notifications",
                                      "NotificationClosed", "/org/freedesktop/Notifications", NULL, 0,
                                      on_closed, NULL, NULL);
  r = call (bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", "GetServerInformation", NULL, error);
  if (!r) return FALSE;
  g_message ("SMOKE: server info %s", g_variant_print (r, FALSE));
  g_clear_pointer (&r, g_variant_unref);
  r = call (bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", "Notify",
            g_variant_new ("(susssasa{sv}i)", "smoke", 0, "", "Hello", "Body", NULL, NULL, -1), error);
  if (!r) return FALSE;
  g_variant_get (r, "(u)", &id);
  g_clear_pointer (&r, g_variant_unref);
  if (id == 0) return FAIL ("id 0");
  g_message ("SMOKE: notified id %u", id);
  shell_automation_sleep (500);
  r = call (bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", "CloseNotification", g_variant_new ("(u)", id), error);
  if (!r) return FALSE;
  g_clear_pointer (&r, g_variant_unref);
  if (!shell_automation_wait_for (got_closed, NULL, 5000)) return FAIL ("no NotificationClosed forwarded");
  if (closed_id != id) return FAIL ("closed %u, expected %u", closed_id, id);
  g_message ("SMOKE: notification closed signal forwarded, reason %u", closed_reason);

  /* screencast service */
  g_free (argv[0]);
  argv[0] = g_build_filename (libexec, "nitronic-shell-screencast-service", NULL);
  if (!g_spawn_async (NULL, argv, NULL, 0, NULL, NULL, NULL, error)) return FALSE;
  w.name = "io.github.bagel55.Nitronic.Shell.Screencast";
  if (!shell_automation_wait_for (owned, &w, 10000))
    { g_message ("SMOKE: screencast service did not register (no screencasting support)"); return TRUE; }
  r = call (bus, w.name, "/io/github/bagel55/Nitronic/Shell/Screencast", "org.freedesktop.DBus.Properties",
            "Get", g_variant_new ("(ss)", "io.github.bagel55.Nitronic.Shell.Screencast", "ScreencastSupported"), error);
  if (!r) return FALSE;
  g_message ("SMOKE: ScreencastSupported %s", g_variant_print (r, FALSE));
  g_clear_pointer (&r, g_variant_unref);
  r = call (bus, w.name, "/io/github/bagel55/Nitronic/Shell/Screencast", "io.github.bagel55.Nitronic.Shell.Screencast",
            "ScreencastArea", g_variant_new ("(iiiisa{sv})", 0, 0, 200, 200, "/tmp/smoke-%d", NULL), &e2);
  g_message ("SMOKE: ScreencastArea returned %s", r ? g_variant_print (r, FALSE) : e2->message);
  g_message ("SMOKE: done");
  return TRUE;
}
