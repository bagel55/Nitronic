/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * NitronicService: what the shell's D-Bus services share: owning their bus
 * name, following the shell and quitting when it goes away.
 * Replaces js/dbusServices/dbusService.js.
 */

#include "config.h"

#include "nitronic-service.h"

#define SHELL_NAME "org.gnome.Shell"

/**
 * nitronic_service_init:
 * @extra_options: (nullable) (transfer full): another option group to parse
 * @introspection_xml: the one interface the service exports
 * @replace: (out): whether --replace was given
 *
 * Parses the command line and connects to the session bus. The caller's
 * service struct starts with a #NitronicService, so the callbacks given
 * @service as their data can cast it to their own type.
 *
 * Returns: %FALSE, with the reason printed, when the service can't start
 */
gboolean
nitronic_service_init (NitronicService *service,
                       int             *argc,
                       char          ***argv,
                       GOptionGroup    *extra_options,
                       const char      *introspection_xml,
                       gboolean        *replace)
{
  g_autoptr (GOptionContext) context = g_option_context_new (NULL);
  g_autoptr (GError) error = NULL;
  GOptionEntry entries[] = {
    { "replace", 0, 0, G_OPTION_ARG_NONE, replace, "Replace a running instance", NULL },
    { NULL }
  };

  g_option_context_add_main_entries (context, entries, NULL);
  if (extra_options)
    g_option_context_add_group (context, extra_options);
  if (!g_option_context_parse (context, argc, argv, &error))
    {
      g_printerr ("%s\n", error->message);
      return FALSE;
    }

  service->connection = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!service->connection)
    {
      g_printerr ("Failed to connect to the session bus: %s\n", error->message);
      return FALSE;
    }

  service->node_info = g_dbus_node_info_new_for_xml (introspection_xml, &error);
  g_assert_no_error (error);
  service->loop = g_main_loop_new (NULL, FALSE);

  return TRUE;
}

static void
on_name_lost (GDBusConnection *connection,
              const char      *name,
              gpointer         user_data)
{
  NitronicService *service = user_data;

  g_main_loop_quit (service->loop);
}

static void
on_shell_appeared (GDBusConnection *connection,
                   const char      *name,
                   const char      *name_owner,
                   gpointer         user_data)
{
  NitronicService *service = user_data;

  g_free (service->shell_name);
  service->shell_name = g_strdup (name_owner);
}

static void
on_shell_vanished (GDBusConnection *connection,
                   const char      *name,
                   gpointer         user_data)
{
  NitronicService *service = user_data;

  g_clear_pointer (&service->shell_name, g_free);
  if (service->shell_vanished)
    service->shell_vanished (service);
  else
    g_main_loop_quit (service->loop); /* not running under the shell */
}

/**
 * nitronic_service_run:
 * @name: the bus name to own
 * @replace: whether to take @name from a running instance
 *
 * Exports the object, then owns @name (and the extra name), and runs until the name is lost or
 * the shell goes away; then unexports it. The object goes up first because
 * the bus hands a caller's message to the new owner the moment it owns the
 * name: when the bus started the service for that call, an object exported
 * from the name-acquired callback would come too late, and GDBus would
 * answer the call that "Object does not exist".
 *
 * Returns: %FALSE, with a warning, when the object couldn't be exported
 */
gboolean
nitronic_service_run (NitronicService *service,
                      const char      *name,
                      gboolean         replace)
{
  GBusNameOwnerFlags flags = G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT;
  g_autoptr (GError) error = NULL;
  guint owner_id, watch_id, extra_owner_id = 0;

  service->object_id = g_dbus_connection_register_object (service->connection,
                                                          service->object_path,
                                                          service->node_info->interfaces[0],
                                                          service->vtable,
                                                          service, NULL, &error);
  if (!service->object_id)
    {
      g_warning ("D-Bus service: failed to export %s: %s", service->object_path, error->message);
      return FALSE;
    }

  watch_id = g_bus_watch_name_on_connection (service->connection, SHELL_NAME,
                                             G_BUS_NAME_WATCHER_FLAGS_NONE,
                                             on_shell_appeared, on_shell_vanished,
                                             service, NULL);

  if (replace)
    flags |= G_BUS_NAME_OWNER_FLAGS_REPLACE;
  owner_id = g_bus_own_name_on_connection (service->connection, name, flags,
                                           NULL, on_name_lost, service, NULL);
  if (service->extra_name)
    extra_owner_id = g_bus_own_name_on_connection (service->connection, service->extra_name,
                                                   G_BUS_NAME_OWNER_FLAGS_REPLACE,
                                                   NULL, NULL, NULL, NULL);

  g_main_loop_run (service->loop);

  if (extra_owner_id)
    g_bus_unown_name (extra_owner_id);
  g_bus_unown_name (owner_id);
  g_bus_unwatch_name (watch_id);
  g_dbus_connection_unregister_object (service->connection, service->object_id);
  service->object_id = 0;
  return TRUE;
}

/**
 * nitronic_service_clear:
 *
 * Flushes what the service sent and frees what nitronic_service_init () made.
 */
void
nitronic_service_clear (NitronicService *service)
{
  if (service->connection)
    g_dbus_connection_flush_sync (service->connection, NULL, NULL);
  g_clear_object (&service->connection);
  g_clear_pointer (&service->loop, g_main_loop_unref);
  g_clear_pointer (&service->node_info, g_dbus_node_info_unref);
  g_clear_pointer (&service->shell_name, g_free);
}
