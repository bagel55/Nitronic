/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The time limits manager's view of the system: the user's state, sleep and
 * a sleep inhibitor from logind, parental controls' session limits and
 * malcontent-timerd's usage records and estimates.
 * Replaces the logind, malcontent and timer queries in
 * js/misc/timeLimitsManager.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>

#include "shell-login-manager.h"
#include "shell-parental-controls.h"
#include "shell-time-limits-manager-private.h"

#define TIMER_BUS_NAME "org.freedesktop.MalcontentTimer1"
#define TIMER_OBJECT_PATH "/org/freedesktop/MalcontentTimer1"
#define TIMER_CHILD_INTERFACE "org.freedesktop.MalcontentTimer1.Child"

typedef struct
{
  ShellTimeLimitsManager *manager;
  GCancellable *cancellable;

  ShellLoginManager *login_manager;
  GDBusProxy *user_proxy;

  GCancellable *inhibit_cancellable;
  GInputStream *inhibitor;

  ShellParentalControls *parental_controls;

  GDBusConnection *system_bus;
  guint estimated_times_changed_id;
} SystemBackend;

static void
on_user_properties_changed (SystemBackend *backend)
{
  shell_time_limits_manager_user_changed (backend->manager);
}

static void
on_user_proxy (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy;
  SystemBackend *backend;

  proxy = shell_login_manager_get_current_user_proxy_finish (SHELL_LOGIN_MANAGER (source),
                                                             result, &error);
  if (!proxy)
    {
      /* no error: not running under logind */
      if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Time limits: failed to get the logind user: %s", error->message);
      return;
    }

  backend = user_data;
  backend->user_proxy = proxy;
  g_signal_connect_swapped (proxy, "g-properties-changed",
                            G_CALLBACK (on_user_properties_changed), backend);

  /* until now the user was assumed to be active */
  shell_time_limits_manager_user_changed (backend->manager);
}

static void
on_prepare_for_sleep (SystemBackend *backend,
                      gboolean       preparing_for_sleep)
{
  shell_time_limits_manager_prepare_for_sleep (backend->manager, preparing_for_sleep);
}

static void
on_session_limits_changed (SystemBackend *backend)
{
  shell_time_limits_manager_session_limits_changed (backend->manager);
}

static void
on_estimated_times_changed (GDBusConnection *connection,
                            const char      *sender_name,
                            const char      *object_path,
                            const char      *interface_name,
                            const char      *signal_name,
                            GVariant        *parameters,
                            gpointer         user_data)
{
  SystemBackend *backend = user_data;

  shell_time_limits_manager_estimated_times_changed (backend->manager);
}

static void
system_attach (gpointer                data,
               ShellTimeLimitsManager *manager)
{
  SystemBackend *backend = data;
  g_autoptr (GError) error = NULL;

  backend->manager = manager;

  backend->login_manager = g_object_ref (shell_login_manager_get_default ());
  g_signal_connect_swapped (backend->login_manager, "prepare-for-sleep",
                            G_CALLBACK (on_prepare_for_sleep), backend);
  shell_login_manager_get_current_user_proxy (backend->login_manager, backend->cancellable,
                                              on_user_proxy, backend);

  backend->parental_controls = g_object_ref (shell_parental_controls_get_default ());
  g_signal_connect_swapped (backend->parental_controls, "session-limits-changed",
                            G_CALLBACK (on_session_limits_changed), backend);

  /* the shell's connection to the system bus already exists */
  backend->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  if (!backend->system_bus)
    {
      g_warning ("Time limits: failed to connect to the system bus: %s", error->message);
      return;
    }

  backend->estimated_times_changed_id =
    g_dbus_connection_signal_subscribe (backend->system_bus, TIMER_BUS_NAME,
                                        TIMER_CHILD_INTERFACE, "EstimatedTimesChanged",
                                        TIMER_OBJECT_PATH, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE,
                                        on_estimated_times_changed, backend, NULL);
}

static void
system_release_inhibitor (gpointer data)
{
  SystemBackend *backend = data;

  g_cancellable_cancel (backend->inhibit_cancellable);
  g_clear_object (&backend->inhibit_cancellable);

  if (backend->inhibitor)
    g_input_stream_close (backend->inhibitor, NULL, NULL);
  g_clear_object (&backend->inhibitor);
}

static void
system_detach (gpointer data)
{
  SystemBackend *backend = data;

  g_cancellable_cancel (backend->cancellable);
  g_clear_object (&backend->cancellable);

  system_release_inhibitor (backend);

  if (backend->login_manager)
    g_signal_handlers_disconnect_by_data (backend->login_manager, backend);
  g_clear_object (&backend->login_manager);

  if (backend->user_proxy)
    g_signal_handlers_disconnect_by_data (backend->user_proxy, backend);
  g_clear_object (&backend->user_proxy);

  if (backend->parental_controls)
    g_signal_handlers_disconnect_by_data (backend->parental_controls, backend);
  g_clear_object (&backend->parental_controls);

  if (backend->estimated_times_changed_id)
    g_dbus_connection_signal_unsubscribe (backend->system_bus, backend->estimated_times_changed_id);
  g_clear_object (&backend->system_bus);

  g_free (backend);
}

static gboolean
system_session_limits_enabled (gpointer data)
{
  SystemBackend *backend = data;

  return shell_parental_controls_session_limits_enabled (backend->parental_controls);
}

static gboolean
system_get_user_active (gpointer data)
{
  SystemBackend *backend = data;
  g_autoptr (GVariant) state = NULL;
  g_autoptr (GVariant) idle_hint = NULL;

  if (!backend->user_proxy)
    return TRUE;

  state = g_dbus_proxy_get_cached_property (backend->user_proxy, "State");
  idle_hint = g_dbus_proxy_get_cached_property (backend->user_proxy, "IdleHint");

  return state && g_variant_is_of_type (state, G_VARIANT_TYPE_STRING) &&
         g_str_equal (g_variant_get_string (state, NULL), "active") &&
         !(idle_hint && g_variant_is_of_type (idle_hint, G_VARIANT_TYPE_BOOLEAN) &&
           g_variant_get_boolean (idle_hint));
}

static gboolean
system_get_preparing_for_sleep (gpointer data)
{
  SystemBackend *backend = data;

  return shell_login_manager_get_preparing_for_sleep (backend->login_manager);
}

static void
on_inhibited (GObject      *source,
              GAsyncResult *result,
              gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GInputStream *inhibitor;
  SystemBackend *backend;

  inhibitor = shell_login_manager_inhibit_finish (SHELL_LOGIN_MANAGER (source), result, &error);
  if (!inhibitor)
    {
      /* no error: not running under logind */
      if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Time limits: failed to inhibit suspend: %s", error->message);
      else if (!error)
        g_clear_object (&((SystemBackend *) user_data)->inhibit_cancellable);
      return;
    }

  backend = user_data;
  g_clear_object (&backend->inhibit_cancellable);
  backend->inhibitor = inhibitor;
}

static void
system_take_inhibitor (gpointer data)
{
  SystemBackend *backend = data;

  if (backend->inhibitor || backend->inhibit_cancellable)
    return;

  backend->inhibit_cancellable = g_cancellable_new ();
  shell_login_manager_inhibit (backend->login_manager,
                               _("Nitronic needs to save screen time data"),
                               backend->inhibit_cancellable, on_inhibited, backend);
}

static void
system_record_usage (gpointer             data,
                     GVariant            *entries,
                     GCancellable        *cancellable,
                     GAsyncReadyCallback  callback,
                     gpointer             user_data)
{
  SystemBackend *backend = data;

  if (!backend->system_bus)
    {
      g_variant_unref (g_variant_ref_sink (entries));
      g_task_report_new_error (NULL, callback, user_data, system_record_usage,
                               G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN,
                               "No system bus");
      return;
    }

  g_dbus_connection_call (backend->system_bus, TIMER_BUS_NAME, TIMER_OBJECT_PATH,
                          TIMER_CHILD_INTERFACE, "RecordUsage",
                          g_variant_new_tuple (&entries, 1), NULL,
                          G_DBUS_CALL_FLAGS_NONE, -1, cancellable, callback, user_data);
}

static gboolean
system_record_usage_finish (gpointer       data,
                            GAsyncResult  *result,
                            GError       **error)
{
  SystemBackend *backend = data;
  g_autoptr (GVariant) reply = NULL;

  /* Only the locally reported error is tagged: a D-Bus reply is a GTask too */
  if (g_async_result_is_tagged (result, system_record_usage))
    return g_task_propagate_boolean (G_TASK (result), error);

  reply = g_dbus_connection_call_finish (backend->system_bus, result, error);
  return reply != NULL;
}

static void
system_get_estimated_times (gpointer             data,
                            GCancellable        *cancellable,
                            GAsyncReadyCallback  callback,
                            gpointer             user_data)
{
  SystemBackend *backend = data;

  if (!backend->system_bus)
    {
      g_task_report_new_error (NULL, callback, user_data, system_get_estimated_times,
                               G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN,
                               "No system bus");
      return;
    }

  g_dbus_connection_call (backend->system_bus, TIMER_BUS_NAME, TIMER_OBJECT_PATH,
                          TIMER_CHILD_INTERFACE, "GetEstimatedTimes",
                          g_variant_new ("(s)", "login-session"),
                          G_VARIANT_TYPE ("(ta{s(btttt)})"),
                          G_DBUS_CALL_FLAGS_NONE, -1, cancellable, callback, user_data);
}

static GVariant *
system_get_estimated_times_finish (gpointer       data,
                                   GAsyncResult  *result,
                                   GError       **error)
{
  SystemBackend *backend = data;

  /* Only the locally reported error is tagged: a D-Bus reply is a GTask too */
  if (g_async_result_is_tagged (result, system_get_estimated_times))
    return g_task_propagate_pointer (G_TASK (result), error);

  return g_dbus_connection_call_finish (backend->system_bus, result, error);
}

static const ShellTimeLimitsBackend system_backend = {
  .attach = system_attach,
  .detach = system_detach,
  .session_limits_enabled = system_session_limits_enabled,
  .get_user_active = system_get_user_active,
  .get_preparing_for_sleep = system_get_preparing_for_sleep,
  .take_inhibitor = system_take_inhibitor,
  .release_inhibitor = system_release_inhibitor,
  .record_usage = system_record_usage,
  .record_usage_finish = system_record_usage_finish,
  .get_estimated_times = system_get_estimated_times,
  .get_estimated_times_finish = system_get_estimated_times_finish,
};

const ShellTimeLimitsBackend *
shell_time_limits_system_backend (void)
{
  return &system_backend;
}

gpointer
shell_time_limits_system_backend_data_new (void)
{
  SystemBackend *backend = g_new0 (SystemBackend, 1);

  backend->cancellable = g_cancellable_new ();
  return backend;
}
