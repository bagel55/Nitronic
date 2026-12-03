/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Owns org.freedesktop.Notifications for applications and forwards it to the
 * shell's notification daemon, adding who sent each notification so the shell
 * can find its app. The shell's signals about a notification come back to
 * this service and go on to the application that sent it. Being a separate
 * D-Bus activatable service lets the name be claimed and answered no matter
 * where the shell is in its startup. Runs while the shell does.
 * Replaces js/dbusServices/notifications/notificationDaemon.js.
 */

#include "config.h"

#include <gio/gio.h>

#include "nitronic-service.h"

#define SERVICE_NAME "io.github.bagel55.Nitronic.Shell.Notifications"
#define FDO_NAME "org.freedesktop.Notifications"
#define OBJECT_PATH "/org/freedesktop/Notifications"
#define INTERFACE_NAME "org.freedesktop.Notifications"
#define SHELL_NAME "org.gnome.Shell"

typedef struct
{
  NitronicService base;

  /* notification id -> unique name of the application that sent it */
  GHashTable *notifications;
  /* unique name -> name watch id */
  GHashTable *senders;
} Service;

static const char introspection_xml[] =
  "<node>"
  "  <interface name='" INTERFACE_NAME "'>"
  "    <method name='Notify'>"
  "      <arg type='s' direction='in'/>"
  "      <arg type='u' direction='in'/>"
  "      <arg type='s' direction='in'/>"
  "      <arg type='s' direction='in'/>"
  "      <arg type='s' direction='in'/>"
  "      <arg type='as' direction='in'/>"
  "      <arg type='a{sv}' direction='in'/>"
  "      <arg type='i' direction='in'/>"
  "      <arg type='u' direction='out'/>"
  "    </method>"
  "    <method name='CloseNotification'><arg type='u' direction='in'/></method>"
  "    <method name='GetCapabilities'><arg type='as' direction='out'/></method>"
  "    <method name='GetServerInformation'>"
  "      <arg type='s' direction='out'/>"
  "      <arg type='s' direction='out'/>"
  "      <arg type='s' direction='out'/>"
  "      <arg type='s' direction='out'/>"
  "    </method>"
  "    <signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal>"
  "    <signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>"
  "    <signal name='ActivationToken'><arg type='u'/><arg type='s'/></signal>"
  "  </interface>"
  "</node>";

static void
return_error (GDBusMethodInvocation *invocation,
              GError                *error)
{
  g_dbus_error_strip_remote_error (error);
  g_dbus_method_invocation_return_gerror (invocation, error);
}

static void
on_sender_vanished (GDBusConnection *connection,
                    const char      *name,
                    gpointer         user_data)
{
  Service *service = user_data;
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, service->notifications);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      if (g_str_equal (value, name))
        g_hash_table_iter_remove (&iter);
    }

  /* frees the watch from within its own callback, which GIO allows */
  g_hash_table_remove (service->senders, name);
}

static void
track_sender (Service    *service,
              const char *sender)
{
  guint watch_id;

  if (g_hash_table_contains (service->senders, sender) ||
      g_strcmp0 (sender, service->base.shell_name) == 0)
    return;

  watch_id = g_bus_watch_name_on_connection (service->base.connection, sender,
                                             G_BUS_NAME_WATCHER_FLAGS_NONE,
                                             NULL, on_sender_vanished, service, NULL);
  g_hash_table_insert (service->senders, g_strdup (sender), GUINT_TO_POINTER (watch_id));
}

/* Only the application that sent a notification may replace or close it. */
static gboolean
check_notification_id (Service               *service,
                       GDBusMethodInvocation *invocation,
                       guint32                id)
{
  const char *owner;

  if (id == 0)
    return TRUE;

  owner = g_hash_table_lookup (service->notifications, GUINT_TO_POINTER (id));
  if (!owner || g_strcmp0 (owner, g_dbus_method_invocation_get_sender (invocation)) == 0)
    return TRUE;

  g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR,
                                                 G_DBUS_ERROR_INVALID_ARGS,
                                                 "Invalid notification ID");
  return FALSE;
}

typedef struct
{
  Service *service;
  GDBusMethodInvocation *invocation;
} Call;

static Call *
call_new (Service               *service,
          GDBusMethodInvocation *invocation)
{
  Call *call = g_new0 (Call, 1);

  call->service = service;
  call->invocation = g_object_ref (invocation);
  return call;
}

static void
call_free (Call *call)
{
  g_object_unref (call->invocation);
  g_free (call);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC (Call, call_free)

static void
on_notified (GObject      *source,
             GAsyncResult *result,
             gpointer      user_data)
{
  g_autoptr (Call) call = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;
  const char *sender;
  guint32 id;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (!reply)
    {
      return_error (call->invocation, error);
      return;
    }

  sender = g_dbus_method_invocation_get_sender (call->invocation);
  g_variant_get (reply, "(u)", &id);
  g_hash_table_insert (call->service->notifications, GUINT_TO_POINTER (id), g_strdup (sender));
  track_sender (call->service, sender);

  /* Takes its own ref: a call reply isn't floating */
  g_dbus_method_invocation_return_value (call->invocation, reply);
}

static void
forward_notify (Call    *call,
                guint32  pid)
{
  Service *service = call->service;
  GVariant *parameters = g_dbus_method_invocation_get_parameters (call->invocation);
  const char *sender = g_dbus_method_invocation_get_sender (call->invocation);
  g_autoptr (GVariant) hints = NULL;
  g_autoptr (GVariant) actions = NULL;
  const char *app_name, *icon, *summary, *body;
  guint32 replaces_id;
  gint32 timeout;
  GVariantDict dict;

  g_variant_get (parameters, "(&su&s&s&s@as@a{sv}i)",
                 &app_name, &replaces_id, &icon, &summary, &body,
                 &actions, &hints, &timeout);

  g_variant_dict_init (&dict, hints);
  g_variant_dict_insert (&dict, "x-shell-sender-pid", "u", pid);
  g_variant_dict_insert (&dict, "x-shell-sender", "s", sender);

  g_dbus_connection_call (service->base.connection, SHELL_NAME, OBJECT_PATH, INTERFACE_NAME,
                          "Notify",
                          g_variant_new ("(susss@as@a{sv}i)",
                                         app_name, replaces_id, icon, summary, body,
                                         actions, g_variant_dict_end (&dict), timeout),
                          G_VARIANT_TYPE ("(u)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, -1,
                          NULL, on_notified, call);
}

static void
on_sender_pid (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  Call *call = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;
  guint32 pid;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (!reply)
    {
      return_error (call->invocation, error);
      call_free (call);
      return;
    }

  g_variant_get (reply, "(u)", &pid);
  forward_notify (call, pid);
}

static void
on_forwarded (GObject      *source,
              GAsyncResult *result,
              gpointer      user_data)
{
  g_autoptr (Call) call = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) reply = NULL;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (!reply)
    {
      return_error (call->invocation, error);
      return;
    }

  track_sender (call->service, g_dbus_method_invocation_get_sender (call->invocation));
  g_dbus_method_invocation_return_value (call->invocation, reply);
}

static void
handle_method_call (GDBusConnection       *connection,
                    const char            *sender,
                    const char            *object_path,
                    const char            *interface_name,
                    const char            *method_name,
                    GVariant              *parameters,
                    GDBusMethodInvocation *invocation,
                    gpointer               user_data)
{
  Service *service = user_data;
  const GVariantType *reply_type;

  if (g_str_equal (method_name, "Notify"))
    {
      guint32 replaces_id;

      g_variant_get_child (parameters, 1, "u", &replaces_id);
      if (!check_notification_id (service, invocation, replaces_id))
        return;

      g_dbus_connection_call (connection, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                              "org.freedesktop.DBus", "GetConnectionUnixProcessID",
                              g_variant_new ("(s)", sender), G_VARIANT_TYPE ("(u)"),
                              G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                              on_sender_pid, call_new (service, invocation));
      return;
    }

  if (g_str_equal (method_name, "CloseNotification"))
    {
      guint32 id;

      g_variant_get (parameters, "(u)", &id);
      if (!check_notification_id (service, invocation, id))
        return;
      reply_type = G_VARIANT_TYPE_UNIT;
    }
  else if (g_str_equal (method_name, "GetCapabilities"))
    {
      reply_type = G_VARIANT_TYPE ("(as)");
    }
  else
    {
      reply_type = G_VARIANT_TYPE ("(ssss)");
    }

  g_dbus_connection_call (connection, SHELL_NAME, OBJECT_PATH, INTERFACE_NAME,
                          method_name, parameters, reply_type,
                          G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, NULL,
                          on_forwarded, call_new (service, invocation));
}

static const GDBusInterfaceVTable interface_vtable = {
  .method_call = handle_method_call,
};

/* The shell sends its signals about a notification to us; pass them on to
 * the application that sent it. */
static void
on_shell_signal (GDBusConnection *connection,
                 const char      *sender_name,
                 const char      *object_path,
                 const char      *interface_name,
                 const char      *signal_name,
                 GVariant        *parameters,
                 gpointer         user_data)
{
  Service *service = user_data;
  g_autoptr (GError) error = NULL;
  const char *destination;
  guint32 id;

  if (!g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(us)")) &&
      !g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(uu)")))
    return;

  g_variant_get_child (parameters, 0, "u", &id);
  destination = g_hash_table_lookup (service->notifications, GUINT_TO_POINTER (id));
  if (destination &&
      !g_dbus_connection_emit_signal (connection, destination, OBJECT_PATH, INTERFACE_NAME,
                                      signal_name, parameters, &error))
    g_warning ("Notifications service: failed to forward %s: %s", signal_name, error->message);

  if (g_str_equal (signal_name, "NotificationClosed"))
    g_hash_table_remove (service->notifications, GUINT_TO_POINTER (id));
}

static void
unwatch (gpointer data)
{
  g_bus_unwatch_name (GPOINTER_TO_UINT (data));
}

int
main (int    argc,
      char **argv)
{
  Service service = {
    .base.object_path = OBJECT_PATH,
    .base.vtable = &interface_vtable,
  };
  gboolean replace = FALSE;
  guint fdo_owner_id, signal_id;

  if (!nitronic_service_init (&service.base, &argc, &argv, NULL, introspection_xml, &replace))
    return 1;

  service.notifications = g_hash_table_new_full (NULL, NULL, NULL, g_free);
  service.senders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, unwatch);

  signal_id = g_dbus_connection_signal_subscribe (service.base.connection, SHELL_NAME,
                                                  INTERFACE_NAME, NULL, OBJECT_PATH, NULL,
                                                  G_DBUS_SIGNAL_FLAGS_NONE,
                                                  on_shell_signal, &service, NULL);

  /* org.freedesktop.Notifications is taken from whoever has it; only our own
   * name decides whether this instance runs */
  fdo_owner_id = g_bus_own_name_on_connection (service.base.connection, FDO_NAME,
                                               G_BUS_NAME_OWNER_FLAGS_REPLACE,
                                               NULL, NULL, NULL, NULL);

  nitronic_service_run (&service.base, SERVICE_NAME, replace);

  g_bus_unown_name (fdo_owner_id);
  g_dbus_connection_signal_unsubscribe (service.base.connection, signal_id);
  g_hash_table_destroy (service.senders);
  g_hash_table_destroy (service.notifications);
  nitronic_service_clear (&service.base);

  return 0;
}
