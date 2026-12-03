/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The login screen asks GDM for the chosen user's running session first; GDM
 * refuses with AccessDenied when there is none, which is nearly every login.
 * Verification must then go on from a fresh session for the same user
 * (BeginVerificationForUser), as GNOME's userVerifier.js did. Starting it
 * with no user made PAM ask "Username:" under the user already chosen.
 *
 * A fake GDM: the Manager on the system bus refuses the reauthentication
 * channel and hands out the address of a peer-to-peer server that records the
 * UserVerifier calls. It runs on its own thread and main context, since
 * libgdm opens its session connection with blocking calls, as GDM's own
 * client library does. */
#include <gdm/gdm-client.h>

#include "shell-user-verifier.h"
#include "test-util.h"

static const char manager_xml[] =
  "<node><interface name='org.gnome.DisplayManager.Manager'>"
  "<method name='OpenReauthenticationChannel'><arg type='s' direction='in'/>"
  "<arg type='s' direction='out'/></method>"
  "<method name='OpenSession'><arg type='s' direction='out'/></method>"
  "</interface></node>";

static const char verifier_xml[] =
  "<node><interface name='org.gnome.DisplayManager.UserVerifier'>"
  "<method name='BeginVerification'><arg type='s' direction='in'/></method>"
  "<method name='BeginVerificationForUser'><arg type='s' direction='in'/>"
  "<arg type='s' direction='in'/></method>"
  "<method name='Cancel'/>"
  "<method name='EnableExtensions'><arg type='as' direction='in'/></method>"
  "</interface></node>";

static GDBusServer *server;
static GPtrArray *peers;
static GDBusNodeInfo *verifier_info;

/* Written by the GDM thread, read by the test */
static int reauth_refused;
static gpointer begun_user;
static int begun_without_user;
static int gdm_ready;   /* 1 serving, -1 failed */

static GMainContext *gdm_context;
static GMainLoop *gdm_loop;

static void
on_verifier_call (GDBusConnection       *connection,
                  const char            *sender,
                  const char            *path,
                  const char            *iface,
                  const char            *method,
                  GVariant              *params,
                  GDBusMethodInvocation *invocation,
                  gpointer               data)
{
  if (g_str_equal (method, "BeginVerificationForUser"))
    {
      const char *service, *user;
      char *copy;

      /* any service: the first family started is gdm-switchable-auth */
      g_variant_get (params, "(&s&s)", &service, &user);
      copy = g_strdup (user);
      if (!g_atomic_pointer_compare_and_exchange (&begun_user, NULL, copy))
        g_free (copy);
    }
  else if (g_str_equal (method, "BeginVerification"))
    {
      g_atomic_int_set (&begun_without_user, 1);
    }

  g_dbus_method_invocation_return_value (invocation, NULL);
}

static const GDBusInterfaceVTable verifier_vtable = { on_verifier_call };

static gboolean
on_new_connection (GDBusServer     *srv,
                   GDBusConnection *connection,
                   gpointer         data)
{
  g_dbus_connection_register_object (connection, "/org/gnome/DisplayManager/Session",
                                     verifier_info->interfaces[0], &verifier_vtable,
                                     NULL, NULL, NULL);
  g_ptr_array_add (peers, g_object_ref (connection));
  return TRUE;
}

static void
on_manager_call (GDBusConnection       *connection,
                 const char            *sender,
                 const char            *path,
                 const char            *iface,
                 const char            *method,
                 GVariant              *params,
                 GDBusMethodInvocation *invocation,
                 gpointer               data)
{
  if (g_str_equal (method, "OpenReauthenticationChannel"))
    {
      g_atomic_int_set (&reauth_refused, 1);
      g_dbus_method_invocation_return_dbus_error (invocation,
                                                  "org.freedesktop.DBus.Error.AccessDenied",
                                                  "No session available");
      return;
    }

  g_dbus_method_invocation_return_value (invocation,
                                         g_variant_new ("(s)",
                                                        g_dbus_server_get_client_address (server)));
}

static const GDBusInterfaceVTable manager_vtable = { on_manager_call };

static void
on_name_acquired (GDBusConnection *c, const char *name, gpointer data)
{
  g_atomic_int_set (&gdm_ready, 1);
}

static void
on_name_lost (GDBusConnection *c, const char *name, gpointer data)
{
  g_atomic_int_set (&gdm_ready, -1);
}

static gpointer
gdm_thread (gpointer data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) system_bus = NULL;
  g_autoptr (GDBusNodeInfo) manager_info = NULL;
  g_autofree char *guid = g_dbus_generate_guid ();
  g_autofree char *address = NULL;
  guint owner_id = 0;

  /* Everything below dispatches in this thread's context */
  g_main_context_push_thread_default (gdm_context);

  system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  verifier_info = g_dbus_node_info_new_for_xml (verifier_xml, &error);
  manager_info = g_dbus_node_info_new_for_xml (manager_xml, &error);
  if (!system_bus || !verifier_info || !manager_info)
    goto out;

  peers = g_ptr_array_new_with_free_func (g_object_unref);
  address = g_strdup_printf ("unix:tmpdir=%s", g_get_tmp_dir ());
  server = g_dbus_server_new_sync (address, G_DBUS_SERVER_FLAGS_NONE, guid, NULL, NULL, &error);
  if (!server)
    goto out;
  g_signal_connect (server, "new-connection", G_CALLBACK (on_new_connection), NULL);
  g_dbus_server_start (server);

  if (!g_dbus_connection_register_object (system_bus, "/org/gnome/DisplayManager/Manager",
                                          manager_info->interfaces[0], &manager_vtable,
                                          NULL, NULL, &error))
    goto out;

  owner_id = g_bus_own_name_on_connection (system_bus, "org.gnome.DisplayManager",
                                           G_BUS_NAME_OWNER_FLAGS_NONE,
                                           on_name_acquired, on_name_lost, NULL, NULL);
  g_main_loop_run (gdm_loop);

out:
  if (error)
    g_warning ("Fake GDM: %s", error->message);
  if (g_atomic_int_get (&gdm_ready) != 1)
    g_atomic_int_set (&gdm_ready, -1);
  if (owner_id)
    g_bus_unown_name (owner_id);
  if (server)
    g_dbus_server_stop (server);
  g_clear_object (&server);
  g_clear_pointer (&peers, g_ptr_array_unref);
  g_clear_pointer (&verifier_info, g_dbus_node_info_unref);
  /* Let the unown and the closed connections go out */
  while (g_main_context_iteration (gdm_context, FALSE))
    ;
  g_main_context_pop_thread_default (gdm_context);
  return NULL;
}

static gboolean
gdm_started (gpointer data)
{
  return g_atomic_int_get (&gdm_ready) != 0;
}

static gboolean
begun (gpointer data)
{
  return g_atomic_pointer_get (&begun_user) != NULL || g_atomic_int_get (&begun_without_user);
}

static gboolean
quit_gdm (gpointer data)
{
  g_main_loop_quit (gdm_loop);
  return G_SOURCE_REMOVE;
}

gboolean
nitronic_shell_test_run (GError **error)
{
  g_autoptr (GdmClient) client = NULL;
  g_autoptr (ShellUserVerifier) verifier = NULL;
  g_autofree char *user = NULL;
  GThread *thread;

  gdm_context = g_main_context_new ();
  gdm_loop = g_main_loop_new (gdm_context, FALSE);
  thread = g_thread_new ("fake-gdm", gdm_thread, NULL);

  shell_automation_wait_for (gdm_started, NULL, 5000);
  if (g_atomic_int_get (&gdm_ready) != 1)
    {
      g_main_context_invoke (gdm_context, quit_gdm, NULL);
      g_thread_join (thread);
      return test_fail (error, "could not serve org.gnome.DisplayManager on the system bus");
    }

  client = gdm_client_new ();
  {
    /* as the login and unlock dialogs do; libgdm expects them */
    const char *extensions[] = {
      gdm_user_verifier_choice_list_interface_info ()->name,
      gdm_user_verifier_custom_json_interface_info ()->name,
      NULL,
    };

    gdm_client_set_enabled_extensions (client, extensions);
  }
  verifier = shell_user_verifier_new (client, FALSE);
  shell_user_verifier_begin (verifier, "bagel", NULL);

  shell_automation_wait_for (begun, NULL, 10000);

  shell_user_verifier_destroy (verifier);
  g_clear_object (&verifier);
  g_clear_object (&client);
  g_main_context_invoke (gdm_context, quit_gdm, NULL);
  g_thread_join (thread);
  g_clear_pointer (&gdm_loop, g_main_loop_unref);
  g_clear_pointer (&gdm_context, g_main_context_unref);

  user = g_atomic_pointer_exchange (&begun_user, NULL);
  if (!g_atomic_int_get (&reauth_refused))
    return test_fail (error, "the verifier never asked for the user's running session");
  if (g_atomic_int_get (&begun_without_user))
    return test_fail (error, "verification began with no user after GDM refused reauthentication");
  if (g_strcmp0 (user, "bagel") != 0)
    return test_fail (error, "verification began for '%s', not 'bagel'",
                      user ? user : "(nobody)");

  return TRUE;
}
