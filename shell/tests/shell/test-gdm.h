/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A fake GDM for test modules that need a login or unlock prompt to come up:
 * org.gnome.DisplayManager's Manager on the system bus hands out the address
 * of a peer-to-peer server whose session object answers the Greeter,
 * UserVerifier and verifier extension interfaces. Every method succeeds with
 * empty values; starting a conversation on gdm-password asks for the user
 * name (no user given) or the password, as GDM's PAM worker does, so the
 * prompt shows its entry. The user each verification began for is recorded.
 * With refuse_reauthentication set before it starts, the Manager refuses the
 * reauthentication channel with AccessDenied, as GDM does when the user has
 * no running session (nearly every login).
 *
 * It runs on its own thread and main context: libgdm opens the greeter's
 * session connection with blocking calls, which would deadlock a fake served
 * from the shell's own loop. */
#pragma once

#include <gdm/gdm-client.h>

#include "test-util.h"

#define TEST_GDM_SESSION_PATH "/org/gnome/DisplayManager/Session"
#define TEST_GDM_PASSWORD_SERVICE "gdm-password"

static const char test_gdm_manager_xml[] =
  "<node><interface name='org.gnome.DisplayManager.Manager'>"
  "<method name='RegisterDisplay'/>"
  "<method name='RegisterSession'/>"
  "<method name='OpenReauthenticationChannel'><arg type='s' direction='in'/>"
  "<arg type='s' direction='out'/></method>"
  "<method name='OpenSession'><arg type='s' direction='out'/></method>"
  "<property name='Version' type='s' access='read'/>"
  "</interface></node>";

typedef struct
{
  GThread *thread;
  GMainContext *context;
  GMainLoop *loop;
  GDBusServer *server;
  GPtrArray *peers;
  int ready;            /* 1 serving, -1 failed */
  gboolean refuse_reauthentication;  /* set before starting */
  int reauth_refused;   /* reauthentication channels refused */
  int began_without_user;  /* BeginVerification calls, on any service */
  GMutex lock;
  char *user;           /* the last user a verification began for, on any service */
} TestGdm;

static TestGdm test_gdm;

/* A zero value of @type, for a fake method's out arguments */
static inline GVariant *
test_gdm_zero (const GVariantType *type)
{
  if (g_variant_type_is_array (type))
    return g_variant_new_array (g_variant_type_element (type), NULL, 0);
  if (g_variant_type_is_tuple (type))
    {
      GVariantBuilder builder;

      g_variant_builder_init (&builder, type);
      for (const GVariantType *item = g_variant_type_first (type); item; item = g_variant_type_next (item))
        g_variant_builder_add_value (&builder, test_gdm_zero (item));
      return g_variant_builder_end (&builder);
    }
  switch (*g_variant_type_peek_string (type))
    {
    case 'b': return g_variant_new_boolean (FALSE);
    case 's': return g_variant_new_string ("");
    case 'o': return g_variant_new_object_path ("/");
    case 'i': return g_variant_new_int32 (0);
    case 'u': return g_variant_new_uint32 (0);
    case 'v': return g_variant_new_variant (g_variant_new_string (""));
    default:
      g_error ("Fake GDM: no zero value for out type %s", g_variant_type_peek_string (type));
    }
}

static inline void
test_gdm_emit (GDBusConnection *connection, const char *signal_name, GVariant *params)
{
  g_dbus_connection_emit_signal (connection, NULL, TEST_GDM_SESSION_PATH,
                                 gdm_user_verifier_interface_info ()->name, signal_name, params, NULL);
}

static inline void
test_gdm_on_session_call (GDBusConnection       *connection,
                          const char            *sender,
                          const char            *path,
                          const char            *iface,
                          const char            *method,
                          GVariant              *params,
                          GDBusMethodInvocation *invocation,
                          gpointer               data)
{
  const GDBusMethodInfo *info = g_dbus_method_invocation_get_method_info (invocation);
  GVariantBuilder out;
  const char *service = NULL;

  g_variant_builder_init (&out, G_VARIANT_TYPE_TUPLE);
  for (int i = 0; info->out_args && info->out_args[i]; i++)
    {
      g_autoptr (GVariantType) type = g_variant_type_new (info->out_args[i]->signature);

      g_variant_builder_add_value (&out, test_gdm_zero (type));
    }
  g_dbus_method_invocation_return_value (invocation, g_variant_builder_end (&out));

  if (!g_str_equal (iface, gdm_user_verifier_interface_info ()->name))
    return;
  if (!g_str_equal (method, "BeginVerification") && !g_str_equal (method, "BeginVerificationForUser"))
    return;

  g_variant_get_child (params, 0, "&s", &service);
  if (g_str_equal (method, "BeginVerificationForUser"))
    {
      g_mutex_lock (&test_gdm.lock);
      g_free (test_gdm.user);
      g_variant_get_child (params, 1, "s", &test_gdm.user);
      g_mutex_unlock (&test_gdm.lock);
    }
  else
    {
      g_atomic_int_inc (&test_gdm.began_without_user);
    }
  if (!g_str_equal (service, TEST_GDM_PASSWORD_SERVICE))
    {
      test_gdm_emit (connection, "ServiceUnavailable", g_variant_new ("(ss)", service, ""));
      return;
    }
  test_gdm_emit (connection, "ConversationStarted", g_variant_new ("(s)", service));
  if (g_str_equal (method, "BeginVerification"))
    test_gdm_emit (connection, "InfoQuery", g_variant_new ("(ss)", service, "Username:"));
  else
    test_gdm_emit (connection, "SecretInfoQuery", g_variant_new ("(ss)", service, "Password:"));
}

static inline gboolean
test_gdm_on_new_connection (GDBusServer *server, GDBusConnection *connection, gpointer data)
{
  static const GDBusInterfaceVTable vtable = { test_gdm_on_session_call };
  GDBusInterfaceInfo *interfaces[] = {
    gdm_greeter_interface_info (),
    gdm_user_verifier_interface_info (),
    gdm_user_verifier_choice_list_interface_info (),
    gdm_user_verifier_custom_json_interface_info (),
  };

  for (guint i = 0; i < G_N_ELEMENTS (interfaces); i++)
    g_dbus_connection_register_object (connection, TEST_GDM_SESSION_PATH, interfaces[i], &vtable,
                                       NULL, NULL, NULL);
  g_ptr_array_add (test_gdm.peers, g_object_ref (connection));
  return TRUE;
}

static inline void
test_gdm_on_manager_call (GDBusConnection       *connection,
                          const char            *sender,
                          const char            *path,
                          const char            *iface,
                          const char            *method,
                          GVariant              *params,
                          GDBusMethodInvocation *invocation,
                          gpointer               data)
{
  if (g_str_equal (method, "OpenReauthenticationChannel") && test_gdm.refuse_reauthentication)
    {
      g_atomic_int_inc (&test_gdm.reauth_refused);
      g_dbus_method_invocation_return_dbus_error (invocation, "org.freedesktop.DBus.Error.AccessDenied",
                                                  "No session available");
    }
  else if (g_str_equal (method, "OpenSession") || g_str_equal (method, "OpenReauthenticationChannel"))
    g_dbus_method_invocation_return_value (invocation,
                                           g_variant_new ("(s)", g_dbus_server_get_client_address (test_gdm.server)));
  else
    g_dbus_method_invocation_return_value (invocation, NULL);
}

static inline GVariant *
test_gdm_get_manager_property (GDBusConnection *connection,
                               const char      *sender,
                               const char      *path,
                               const char      *iface,
                               const char      *property,
                               GError         **error,
                               gpointer         data)
{
  return g_variant_new_string ("49.0");
}

static inline void
test_gdm_on_name (GDBusConnection *connection, const char *name, gpointer data)
{
  g_atomic_int_set (&test_gdm.ready, GPOINTER_TO_INT (data));
}

static inline gpointer
test_gdm_thread (gpointer data)
{
  static const GDBusInterfaceVTable manager_vtable = { test_gdm_on_manager_call,
                                                       test_gdm_get_manager_property };
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) system_bus = NULL;
  g_autoptr (GDBusNodeInfo) manager_info = NULL;
  g_autofree char *guid = g_dbus_generate_guid ();
  g_autofree char *address = g_strdup_printf ("unix:tmpdir=%s", g_get_tmp_dir ());
  guint owner_id = 0;

  g_main_context_push_thread_default (test_gdm.context);

  system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  manager_info = g_dbus_node_info_new_for_xml (test_gdm_manager_xml, &error);
  if (!system_bus || !manager_info)
    goto out;

  test_gdm.peers = g_ptr_array_new_with_free_func (g_object_unref);
  test_gdm.server = g_dbus_server_new_sync (address, G_DBUS_SERVER_FLAGS_NONE, guid, NULL, NULL, &error);
  if (!test_gdm.server)
    goto out;
  g_signal_connect (test_gdm.server, "new-connection", G_CALLBACK (test_gdm_on_new_connection), NULL);
  g_dbus_server_start (test_gdm.server);

  if (!g_dbus_connection_register_object (system_bus, "/org/gnome/DisplayManager/Manager",
                                          manager_info->interfaces[0], &manager_vtable,
                                          NULL, NULL, &error))
    goto out;
  owner_id = g_bus_own_name_on_connection_with_closures (
    system_bus, "org.gnome.DisplayManager", G_BUS_NAME_OWNER_FLAGS_NONE,
    g_cclosure_new (G_CALLBACK (test_gdm_on_name), GINT_TO_POINTER (1), NULL),
    g_cclosure_new (G_CALLBACK (test_gdm_on_name), GINT_TO_POINTER (-1), NULL));
  g_main_loop_run (test_gdm.loop);

out:
  if (error)
    g_printerr ("Fake GDM: %s\n", error->message);
  if (g_atomic_int_get (&test_gdm.ready) != 1)
    g_atomic_int_set (&test_gdm.ready, -1);
  if (owner_id)
    g_bus_unown_name (owner_id);
  if (test_gdm.server)
    g_dbus_server_stop (test_gdm.server);
  g_clear_object (&test_gdm.server);
  if (test_gdm.peers)
    for (guint i = 0; i < test_gdm.peers->len; i++)
      g_dbus_connection_close_sync (test_gdm.peers->pdata[i], NULL, NULL);
  g_clear_pointer (&test_gdm.peers, g_ptr_array_unref);
  /* Let the unown and the closed connections go out */
  while (g_main_context_iteration (test_gdm.context, FALSE))
    ;
  g_main_context_pop_thread_default (test_gdm.context);
  return NULL;
}

static inline gboolean
test_gdm_started (gpointer data)
{
  return g_atomic_int_get (&test_gdm.ready) != 0;
}

static inline gboolean
test_gdm_serving (void)
{
  return g_atomic_int_get (&test_gdm.ready) == 1;
}

static inline void
test_gdm_spawn (void)
{
  test_gdm.context = g_main_context_new ();
  test_gdm.loop = g_main_loop_new (test_gdm.context, FALSE);
  test_gdm.thread = g_thread_new ("fake-gdm", test_gdm_thread, NULL);
}

/* Starts the fake and waits until it owns its name; test_gdm_stop () joins
 * its thread either way */
static inline gboolean
test_gdm_start (GError **error)
{
  test_gdm_spawn ();
  shell_automation_wait_for (test_gdm_started, NULL, 5000);
  if (!test_gdm_serving ())
    return test_fail (error, "could not serve org.gnome.DisplayManager on the system bus");
  return TRUE;
}

static inline void
test_gdm_start_early (void)
{
  test_gdm_spawn ();
  for (int i = 0; i < 500 && !test_gdm_started (NULL); i++)
    g_usleep (10000);
  if (!test_gdm_serving ())
    g_printerr ("Fake GDM: could not serve org.gnome.DisplayManager on the system bus\n");
}

/* The last user a verification began for, or NULL */
static inline char *
test_gdm_dup_user (void)
{
  char *user;

  g_mutex_lock (&test_gdm.lock);
  user = g_strdup (test_gdm.user);
  g_mutex_unlock (&test_gdm.lock);
  return user;
}

static inline gboolean
test_gdm_quit (gpointer data)
{
  g_main_loop_quit (test_gdm.loop);
  return G_SOURCE_REMOVE;
}

static inline void
test_gdm_stop (void)
{
  if (!test_gdm.thread)
    return;
  g_main_context_invoke (test_gdm.context, test_gdm_quit, NULL);
  g_thread_join (test_gdm.thread);
  test_gdm.thread = NULL;
  g_clear_pointer (&test_gdm.loop, g_main_loop_unref);
  g_clear_pointer (&test_gdm.context, g_main_context_unref);
  g_clear_pointer (&test_gdm.user, g_free);
}
