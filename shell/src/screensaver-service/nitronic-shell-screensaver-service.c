/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Owns org.gnome.ScreenSaver for applications and forwards it to the shell's
 * screen shield, which serves the same interface under its own name. Being a
 * separate D-Bus activatable service lets the name be claimed and answered
 * no matter where the shell is in its startup. Runs while the shell does.
 */
#include "config.h"

#include <gio/gio.h>

#define SERVICE_NAME "org.gnome.ScreenSaver"
#define OBJECT_PATH "/org/gnome/ScreenSaver"
#define INTERFACE_NAME "org.gnome.ScreenSaver"
#define SHELL_NAME "org.gnome.Shell"
#define SCREEN_SHIELD_NAME "io.github.bagel55.Nitronic.Shell.ScreenShield"

typedef struct
{
  GMainLoop *loop;
  GDBusConnection *connection;
  GDBusInterfaceInfo *interface_info;
  guint object_id;
} Service;

static void
on_forwarded (GObject      *source,
              GAsyncResult *result,
              gpointer      user_data)
{
  g_autoptr (GDBusMethodInvocation) invocation = user_data;
  g_autoptr (GError) error = NULL;
  GVariant *reply;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (reply)
    {
      g_dbus_method_invocation_return_value (invocation, reply);
      g_variant_unref (reply);
    }
  else
    {
      g_dbus_error_strip_remote_error (error);
      g_dbus_method_invocation_return_gerror (invocation, error);
    }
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
  const GDBusMethodInfo *method = g_dbus_method_invocation_get_method_info (invocation);
  g_autoptr (GVariantType) reply_type = NULL;
  GVariantType **types = NULL;
  int n_out = 0;

  /* the reply type, from the out arguments */
  while (method->out_args && method->out_args[n_out])
    n_out++;
  types = g_new0 (GVariantType *, n_out + 1);
  for (int i = 0; i < n_out; i++)
    types[i] = (GVariantType *) G_VARIANT_TYPE (method->out_args[i]->signature);
  reply_type = g_variant_type_new_tuple ((const GVariantType * const *) types, n_out);
  g_free (types);

  g_dbus_connection_call (connection, SCREEN_SHIELD_NAME, OBJECT_PATH, INTERFACE_NAME,
                          method_name, parameters, reply_type,
                          G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, NULL,
                          on_forwarded, g_object_ref (invocation));
}

static const GDBusInterfaceVTable interface_vtable = {
  .method_call = handle_method_call,
};

static void
on_shield_signal (GDBusConnection *connection,
                  const char      *sender_name,
                  const char      *object_path,
                  const char      *interface_name,
                  const char      *signal_name,
                  GVariant        *parameters,
                  gpointer         user_data)
{
  g_autoptr (GError) error = NULL;

  if (!g_dbus_connection_emit_signal (connection, NULL, OBJECT_PATH, INTERFACE_NAME,
                                      signal_name, parameters, &error))
    g_warning ("Failed to forward %s: %s", signal_name, error->message);
}

static void
on_name_acquired (GDBusConnection *connection,
                  const char      *name,
                  gpointer         user_data)
{
  Service *service = user_data;
  g_autoptr (GError) error = NULL;

  if (service->object_id)
    return;

  service->object_id = g_dbus_connection_register_object (connection, OBJECT_PATH,
                                                          service->interface_info,
                                                          &interface_vtable,
                                                          service, NULL, &error);
  if (!service->object_id)
    {
      g_warning ("Failed to export %s: %s", OBJECT_PATH, error->message);
      g_main_loop_quit (service->loop);
    }
}

static void
on_name_lost (GDBusConnection *connection,
              const char      *name,
              gpointer         user_data)
{
  Service *service = user_data;

  g_main_loop_quit (service->loop);
}

static void
on_shell_vanished (GDBusConnection *connection,
                   const char      *name,
                   gpointer         user_data)
{
  Service *service = user_data;

  /* not running under the shell */
  g_main_loop_quit (service->loop);
}

static const char introspection_xml[] =
  "<node>"
  "  <interface name='" INTERFACE_NAME "'>"
  "    <method name='Lock'/>"
  "    <method name='GetActive'><arg type='b' direction='out' name='active'/></method>"
  "    <method name='SetActive'><arg type='b' direction='in' name='value'/></method>"
  "    <method name='GetActiveTime'><arg type='u' direction='out' name='value'/></method>"
  "    <signal name='ActiveChanged'><arg type='b' name='new_value'/></signal>"
  "    <signal name='WakeUpScreen'/>"
  "  </interface>"
  "</node>";

int
main (int    argc,
      char **argv)
{
  g_autoptr (GDBusNodeInfo) node_info = NULL;
  g_autoptr (GError) error = NULL;
  gboolean replace = FALSE;
  GOptionEntry entries[] = {
    { "replace", 0, 0, G_OPTION_ARG_NONE, &replace, "Replace a running instance", NULL },
    { NULL }
  };
  g_autoptr (GOptionContext) context = g_option_context_new (NULL);
  GBusNameOwnerFlags flags = G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT;
  Service service = { 0 };
  guint owner_id, watch_id, active_id, wake_id;

  g_option_context_add_main_entries (context, entries, NULL);
  if (!g_option_context_parse (context, &argc, &argv, &error))
    {
      g_printerr ("%s\n", error->message);
      return 1;
    }

  service.connection = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!service.connection)
    {
      g_printerr ("Failed to connect to the session bus: %s\n", error->message);
      return 1;
    }

  node_info = g_dbus_node_info_new_for_xml (introspection_xml, &error);
  g_assert_no_error (error);
  service.interface_info = node_info->interfaces[0];
  service.loop = g_main_loop_new (NULL, FALSE);

  active_id = g_dbus_connection_signal_subscribe (service.connection, SCREEN_SHIELD_NAME,
                                                  INTERFACE_NAME, "ActiveChanged", OBJECT_PATH,
                                                  NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                                  on_shield_signal, &service, NULL);
  wake_id = g_dbus_connection_signal_subscribe (service.connection, SCREEN_SHIELD_NAME,
                                                INTERFACE_NAME, "WakeUpScreen", OBJECT_PATH,
                                                NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                                on_shield_signal, &service, NULL);

  watch_id = g_bus_watch_name_on_connection (service.connection, SHELL_NAME,
                                             G_BUS_NAME_WATCHER_FLAGS_NONE,
                                             NULL, on_shell_vanished, &service, NULL);

  if (replace)
    flags |= G_BUS_NAME_OWNER_FLAGS_REPLACE;
  owner_id = g_bus_own_name_on_connection (service.connection, SERVICE_NAME, flags,
                                           on_name_acquired, on_name_lost, &service, NULL);

  g_main_loop_run (service.loop);

  g_bus_unown_name (owner_id);
  g_bus_unwatch_name (watch_id);
  g_dbus_connection_signal_unsubscribe (service.connection, active_id);
  g_dbus_connection_signal_unsubscribe (service.connection, wake_id);
  if (service.object_id)
    g_dbus_connection_unregister_object (service.connection, service.object_id);
  g_dbus_connection_flush_sync (service.connection, NULL, NULL);
  g_clear_object (&service.connection);
  g_main_loop_unref (service.loop);

  return 0;
}
