/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Owns org.gnome.ScreenSaver for applications and forwards it to the shell's
 * screen shield, which serves the same interface under its own name. Being a
 * separate D-Bus activatable service lets the name be claimed and answered
 * no matter where the shell is in its startup. Runs while the shell does.
 * Replaces js/dbusServices/screensaver/screenSaverService.js.
 */

#include "config.h"

#include <gio/gio.h>

#include "nitronic-service.h"

#define SERVICE_NAME "org.gnome.ScreenSaver"
#define OBJECT_PATH "/org/gnome/ScreenSaver"
#define INTERFACE_NAME "org.gnome.ScreenSaver"
#define SCREEN_SHIELD_NAME "io.github.bagel55.Nitronic.Shell.ScreenShield"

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
    g_warning ("Screensaver service: failed to forward %s: %s", signal_name, error->message);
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
  NitronicService service = {
    .object_path = OBJECT_PATH,
    .vtable = &interface_vtable,
  };
  gboolean replace = FALSE;
  guint active_id, wake_id;

  if (!nitronic_service_init (&service, &argc, &argv, NULL, introspection_xml, &replace))
    return 1;

  active_id = g_dbus_connection_signal_subscribe (service.connection, SCREEN_SHIELD_NAME,
                                                  INTERFACE_NAME, "ActiveChanged", OBJECT_PATH,
                                                  NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                                  on_shield_signal, &service, NULL);
  wake_id = g_dbus_connection_signal_subscribe (service.connection, SCREEN_SHIELD_NAME,
                                                INTERFACE_NAME, "WakeUpScreen", OBJECT_PATH,
                                                NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                                on_shield_signal, &service, NULL);

  nitronic_service_run (&service, SERVICE_NAME, replace);

  g_dbus_connection_signal_unsubscribe (service.connection, active_id);
  g_dbus_connection_signal_unsubscribe (service.connection, wake_id);
  nitronic_service_clear (&service);

  return 0;
}
