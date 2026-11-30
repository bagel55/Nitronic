/*
 * ShellLoginManager: the shell's view of logind (sleep, inhibitors, the
 * current user and session, the session list), plus the display manager
 * registration calls. Without systemd every async call stays pending
 * forever, so callers simply never get a session to watch. Replaces
 * js/misc/loginManager.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <stdlib.h>
#include <unistd.h>
#include <gio/gunixfdlist.h>
#include <gio/gunixinputstream.h>

#include "shell-login-manager.h"
#include "shell-util.h"

#define LOGIN1_NAME "org.freedesktop.login1"
#define LOGIN1_PATH "/org/freedesktop/login1"
#define MANAGER_IFACE LOGIN1_NAME ".Manager"
#define SESSION_IFACE LOGIN1_NAME ".Session"
#define USER_IFACE LOGIN1_NAME ".User"

struct _ShellLoginManager
{
  GObject parent_instance;

  gboolean have_systemd;
  GDBusProxy *proxy;          /* org.freedesktop.login1.Manager */
  GDBusProxy *user_proxy;
  GDBusProxy *session_proxy;
  gboolean preparing_for_sleep;

  /* Waiters for the manager proxy, and calls that never finish without
   * systemd */
  GList *pending;
  GPtrArray *never;
};

G_DEFINE_FINAL_TYPE (ShellLoginManager, shell_login_manager, G_TYPE_OBJECT)

enum { PROP_0, PROP_PREPARING_FOR_SLEEP, N_PROPS };
static GParamSpec *props[N_PROPS];

enum { PREPARE_FOR_SLEEP, SESSION_REMOVED, N_SIGNALS };
static guint signals[N_SIGNALS];

static gboolean
have_systemd (void)
{
  return access ("/run/systemd/seats", F_OK) >= 0;
}

static void
on_manager_signal (GDBusProxy        *proxy,
                   const char        *sender,
                   const char        *signal_name,
                   GVariant          *parameters,
                   ShellLoginManager *self)
{
  if (g_str_equal (signal_name, "PrepareForSleep"))
    {
      gboolean about_to_suspend;

      g_variant_get (parameters, "(b)", &about_to_suspend);
      self->preparing_for_sleep = about_to_suspend;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_PREPARING_FOR_SLEEP]);
      g_signal_emit (self, signals[PREPARE_FOR_SLEEP], 0, about_to_suspend);
    }
  else if (g_str_equal (signal_name, "SessionRemoved"))
    {
      const char *id;

      g_variant_get (parameters, "(&s&o)", &id, NULL);
      g_signal_emit (self, signals[SESSION_REMOVED], 0, id);
    }
}

static void
on_manager_proxy_ready (GObject      *source,
                        GAsyncResult *res,
                        gpointer      data)
{
  ShellLoginManager *self = data;
  g_autoptr (GError) error = NULL;
  GList *pending;

  self->proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  if (self->proxy)
    g_signal_connect (self->proxy, "g-signal", G_CALLBACK (on_manager_signal), self);
  else
    g_warning ("Failed to connect to logind: %s", error->message);

  pending = g_steal_pointer (&self->pending);
  for (GList *l = pending; l; l = l->next)
    {
      GTask *task = l->data;
      void (*func) (GTask *) = g_object_get_data (G_OBJECT (task), "shell-login-step");

      if (self->proxy)
        func (task);
      else
        g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_FAILED,
                                 "No connection to logind");
      g_object_unref (task);
    }
  g_list_free (pending);
  g_object_unref (self);
}

/* Runs @step once the manager proxy exists; without systemd parks the task */
static void
with_manager (ShellLoginManager *self,
              GTask             *task,
              void             (*step) (GTask *task))
{
  if (!self->have_systemd)
    {
      g_ptr_array_add (self->never, task);
      return;
    }

  if (self->proxy)
    {
      step (task);
      g_object_unref (task);
      return;
    }

  g_object_set_data (G_OBJECT (task), "shell-login-step", (gpointer) step);
  self->pending = g_list_append (self->pending, task);
}

static void
shell_login_manager_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  ShellLoginManager *self = SHELL_LOGIN_MANAGER (object);

  switch (prop_id)
    {
    case PROP_PREPARING_FOR_SLEEP:
      g_value_set_boolean (value, self->preparing_for_sleep);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_login_manager_finalize (GObject *object)
{
  ShellLoginManager *self = SHELL_LOGIN_MANAGER (object);

  g_clear_object (&self->proxy);
  g_clear_object (&self->user_proxy);
  g_clear_object (&self->session_proxy);
  g_ptr_array_unref (self->never);

  G_OBJECT_CLASS (shell_login_manager_parent_class)->finalize (object);
}

static void
shell_login_manager_class_init (ShellLoginManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_login_manager_get_property;
  object_class->finalize = shell_login_manager_finalize;

  /**
   * ShellLoginManager:preparing-for-sleep:
   *
   * Whether the machine is about to suspend: true between the paired
   * emissions of #ShellLoginManager::prepare-for-sleep.
   */
  props[PROP_PREPARING_FOR_SLEEP] =
    g_param_spec_boolean ("preparing-for-sleep", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[PREPARE_FOR_SLEEP] =
    g_signal_new ("prepare-for-sleep", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
  signals[SESSION_REMOVED] =
    g_signal_new ("session-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
shell_login_manager_init (ShellLoginManager *self)
{
  self->never = g_ptr_array_new_with_free_func (g_object_unref);
  self->have_systemd = have_systemd ();

  if (self->have_systemd)
    g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE,
                              shell_util_lookup_dbus_interface (MANAGER_IFACE),
                              LOGIN1_NAME, LOGIN1_PATH, MANAGER_IFACE, NULL,
                              on_manager_proxy_ready, g_object_ref (self));
}

/**
 * shell_login_manager_get_default:
 *
 * Returns: (transfer none): the login manager
 */
ShellLoginManager *
shell_login_manager_get_default (void)
{
  static ShellLoginManager *instance;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_LOGIN_MANAGER, NULL);
  return instance;
}

gboolean
shell_login_manager_get_preparing_for_sleep (ShellLoginManager *self)
{
  return self->preparing_for_sleep;
}

/* Proxies for an object path, created off the main loop's back */

static void
on_object_proxy_ready (GObject      *source,
                       GAsyncResult *res,
                       gpointer      data)
{
  g_autoptr (GTask) task = data;
  GError *error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);

  if (proxy)
    g_task_return_pointer (task, proxy, g_object_unref);
  else
    g_task_return_error (task, error);
}

static void
new_object_proxy (const char *object_path,
                  const char *iface,
                  GTask      *task)
{
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE,
                            shell_util_lookup_dbus_interface (iface),
                            LOGIN1_NAME, object_path, iface,
                            g_task_get_cancellable (task),
                            on_object_proxy_ready, task);
}

/* The current user */

static void
on_user_proxy (GObject      *source,
               GAsyncResult *res,
               gpointer      data)
{
  g_autoptr (GTask) task = data;
  ShellLoginManager *self = g_task_get_source_object (task);
  GError *error = NULL;

  g_clear_object (&self->user_proxy);
  self->user_proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  if (!self->user_proxy)
    {
      g_warning ("Could not get a proxy for user %d: %s", getuid (), error->message);
      g_task_return_error (task, error);
      return;
    }
  g_task_return_pointer (task, g_object_ref (self->user_proxy), g_object_unref);
}

static void
on_get_user (GObject      *source,
             GAsyncResult *res,
             gpointer      data)
{
  g_autoptr (GTask) task = data;
  GError *error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);
  GCancellable *cancellable;
  const char *path;

  if (!ret)
    {
      g_warning ("Could not get a proxy for user %d: %s", getuid (), error->message);
      g_task_return_error (task, error);
      return;
    }

  g_variant_get (ret, "(&o)", &path);
  cancellable = g_task_get_cancellable (task);
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE,
                            shell_util_lookup_dbus_interface (USER_IFACE),
                            LOGIN1_NAME, path, USER_IFACE,
                            cancellable, on_user_proxy, g_steal_pointer (&task));
}

static void
get_user_step (GTask *task)
{
  ShellLoginManager *self = g_task_get_source_object (task);

  g_dbus_proxy_call (self->proxy, "GetUser", g_variant_new ("(u)", getuid ()),
                     G_DBUS_CALL_FLAGS_NONE, -1, g_task_get_cancellable (task),
                     on_get_user, g_object_ref (task));
}

/**
 * shell_login_manager_get_current_user_proxy:
 * @self: the login manager
 * @cancellable: (nullable): a cancellable
 * @callback: called with the proxy
 * @user_data: data for @callback
 *
 * Gets a proxy for the logind user object of the shell's user.
 */
void
shell_login_manager_get_current_user_proxy (ShellLoginManager   *self,
                                            GCancellable        *cancellable,
                                            GAsyncReadyCallback  callback,
                                            gpointer             user_data)
{
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  g_task_set_source_tag (task, shell_login_manager_get_current_user_proxy);
  if (self->user_proxy)
    {
      g_task_return_pointer (task, g_object_ref (self->user_proxy), g_object_unref);
      g_object_unref (task);
      return;
    }
  with_manager (self, task, get_user_step);
}

/**
 * shell_login_manager_get_current_user_proxy_finish:
 * @self: the login manager
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full): a proxy for org.freedesktop.login1.User
 */
GDBusProxy *
shell_login_manager_get_current_user_proxy_finish (ShellLoginManager  *self,
                                                   GAsyncResult       *result,
                                                   GError            **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* The current session */

static void
on_session_proxy (GObject      *source,
                  GAsyncResult *res,
                  gpointer      data)
{
  g_autoptr (GTask) task = data;
  ShellLoginManager *self = g_task_get_source_object (task);
  GError *error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);

  if (!proxy)
    {
      g_warning ("Could not get proxy for session: %s", error->message);
      g_task_return_error (task, error);
      return;
    }
  g_clear_object (&self->session_proxy);
  self->session_proxy = proxy;
  g_task_return_pointer (task, g_object_ref (proxy), g_object_unref);
}

static void
on_get_session (GObject      *source,
                GAsyncResult *res,
                gpointer      data)
{
  g_autoptr (GTask) task = data;
  GError *error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);
  GCancellable *cancellable;
  const char *path;

  if (!ret)
    {
      g_warning ("Could not get proxy for session %s: %s",
                 (char *) g_task_get_task_data (task), error->message);
      g_task_return_error (task, error);
      return;
    }

  g_variant_get (ret, "(&o)", &path);
  cancellable = g_task_get_cancellable (task);
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE,
                            shell_util_lookup_dbus_interface (SESSION_IFACE),
                            LOGIN1_NAME, path, SESSION_IFACE,
                            cancellable, on_session_proxy, g_steal_pointer (&task));
}

static void
get_session_by_id (GTask *task)
{
  ShellLoginManager *self = g_task_get_source_object (task);
  const char *id = g_task_get_task_data (task);

  g_message ("Will monitor session %s", id);
  g_dbus_proxy_call (self->proxy, "GetSession", g_variant_new ("(s)", id),
                     G_DBUS_CALL_FLAGS_NONE, -1, g_task_get_cancellable (task),
                     on_get_session, g_object_ref (task));
}

static void
on_auto_session (GObject      *source,
                 GAsyncResult *res,
                 gpointer      data)
{
  g_autoptr (GTask) task = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusProxy) auto_session = g_dbus_proxy_new_for_bus_finish (res, &error);
  g_autoptr (GVariant) id = NULL;

  if (auto_session)
    id = g_dbus_proxy_get_cached_property (auto_session, "Id");
  if (!id)
    {
      g_warning ("Failed to get session from logind: %s",
                 error ? error->message : "no session id");
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No session");
      return;
    }

  g_task_set_task_data (task, g_variant_dup_string (id, NULL), g_free);
  get_session_by_id (task);
}

static void
get_session_step (GTask *task)
{
  const char *id = g_getenv ("XDG_SESSION_ID");

  if (id)
    {
      g_task_set_task_data (task, g_strdup (id), g_free);
      get_session_by_id (task);
      return;
    }

  g_message ("Unset XDG_SESSION_ID, getCurrentSessionProxy() called outside a user session. "
             "Asking logind directly.");
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE,
                            shell_util_lookup_dbus_interface (SESSION_IFACE),
                            LOGIN1_NAME, LOGIN1_PATH "/session/auto", SESSION_IFACE,
                            g_task_get_cancellable (task), on_auto_session,
                            g_object_ref (task));
}

/**
 * shell_login_manager_get_current_session_proxy:
 * @self: the login manager
 * @cancellable: (nullable): a cancellable
 * @callback: called with the proxy
 * @user_data: data for @callback
 *
 * Gets a proxy for the logind session the shell runs in.
 */
void
shell_login_manager_get_current_session_proxy (ShellLoginManager   *self,
                                               GCancellable        *cancellable,
                                               GAsyncReadyCallback  callback,
                                               gpointer             user_data)
{
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  g_task_set_source_tag (task, shell_login_manager_get_current_session_proxy);
  if (self->session_proxy)
    {
      g_task_return_pointer (task, g_object_ref (self->session_proxy), g_object_unref);
      g_object_unref (task);
      return;
    }
  with_manager (self, task, get_session_step);
}

/**
 * shell_login_manager_get_current_session_proxy_finish:
 * @self: the login manager
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full): a proxy for org.freedesktop.login1.Session
 */
GDBusProxy *
shell_login_manager_get_current_session_proxy_finish (ShellLoginManager  *self,
                                                      GAsyncResult       *result,
                                                      GError            **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* Any session, by object path */

static void
get_path_step (GTask *task)
{
  new_object_proxy (g_task_get_task_data (task), SESSION_IFACE, g_object_ref (task));
}

/**
 * shell_login_manager_get_session_proxy:
 * @self: the login manager
 * @object_path: a logind session object path
 * @cancellable: (nullable): a cancellable
 * @callback: called with the proxy
 * @user_data: data for @callback
 *
 * Gets a proxy for the session at @object_path.
 */
void
shell_login_manager_get_session_proxy (ShellLoginManager   *self,
                                       const char          *object_path,
                                       GCancellable        *cancellable,
                                       GAsyncReadyCallback  callback,
                                       gpointer             user_data)
{
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  g_task_set_source_tag (task, shell_login_manager_get_session_proxy);
  g_task_set_task_data (task, g_strdup (object_path), g_free);
  with_manager (self, task, get_path_step);
}

/**
 * shell_login_manager_get_session_proxy_finish:
 * @self: the login manager
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full): a proxy for org.freedesktop.login1.Session
 */
GDBusProxy *
shell_login_manager_get_session_proxy_finish (ShellLoginManager  *self,
                                              GAsyncResult       *result,
                                              GError            **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* Session list */

static void
on_list_sessions (GObject      *source,
                  GAsyncResult *res,
                  gpointer      data)
{
  g_autoptr (GTask) task = data;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, NULL);

  if (ret)
    g_task_return_pointer (task, g_variant_get_child_value (ret, 0),
                           (GDestroyNotify) g_variant_unref);
  else
    g_task_return_pointer (task, g_variant_ref_sink (g_variant_new_array (G_VARIANT_TYPE ("(susso)"), NULL, 0)),
                           (GDestroyNotify) g_variant_unref);
}

static void
list_sessions_step (GTask *task)
{
  ShellLoginManager *self = g_task_get_source_object (task);

  g_dbus_proxy_call (self->proxy, "ListSessions", NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                     g_task_get_cancellable (task), on_list_sessions, g_object_ref (task));
}

/**
 * shell_login_manager_list_sessions:
 * @self: the login manager
 * @cancellable: (nullable): a cancellable
 * @callback: called with the list
 * @user_data: data for @callback
 *
 * Lists the sessions logind knows about.
 */
void
shell_login_manager_list_sessions (ShellLoginManager   *self,
                                   GCancellable        *cancellable,
                                   GAsyncReadyCallback  callback,
                                   gpointer             user_data)
{
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  g_task_set_source_tag (task, shell_login_manager_list_sessions);
  if (!self->have_systemd)
    {
      g_task_return_pointer (task, g_variant_ref_sink (g_variant_new_array (G_VARIANT_TYPE ("(susso)"), NULL, 0)),
                             (GDestroyNotify) g_variant_unref);
      g_object_unref (task);
      return;
    }
  with_manager (self, task, list_sessions_step);
}

/**
 * shell_login_manager_list_sessions_finish:
 * @self: the login manager
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full): an `a(susso)` of (id, uid, user, seat, path);
 *   empty if logind could not be asked
 */
GVariant *
shell_login_manager_list_sessions_finish (ShellLoginManager  *self,
                                          GAsyncResult       *result,
                                          GError            **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* Sleep inhibitor */

static void
on_inhibit (GObject      *source,
            GAsyncResult *res,
            gpointer      data)
{
  g_autoptr (GTask) task = data;
  g_autoptr (GUnixFDList) fd_list = NULL;
  GError *error = NULL;
  g_autoptr (GVariant) ret =
    g_dbus_proxy_call_with_unix_fd_list_finish (G_DBUS_PROXY (source), &fd_list, res, &error);
  int n_fds = 0;
  g_autofree int *fds = NULL;

  if (!ret)
    {
      g_task_return_error (task, error);
      return;
    }

  if (fd_list)
    fds = g_unix_fd_list_steal_fds (fd_list, &n_fds);
  if (n_fds < 1)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_FAILED, "No inhibitor fd");
      return;
    }
  for (int i = 1; i < n_fds; i++)
    close (fds[i]);

  g_task_return_pointer (task, g_unix_input_stream_new (fds[0], TRUE), g_object_unref);
}

static void
inhibit_step (GTask *task)
{
  ShellLoginManager *self = g_task_get_source_object (task);

  g_dbus_proxy_call_with_unix_fd_list (self->proxy, "Inhibit",
                                       g_variant_new ("(ssss)", "sleep", "Nitronic Shell",
                                                      (char *) g_task_get_task_data (task),
                                                      "delay"),
                                       G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                                       g_task_get_cancellable (task),
                                       on_inhibit, g_object_ref (task));
}

/**
 * shell_login_manager_inhibit:
 * @self: the login manager
 * @reason: why sleep should wait
 * @cancellable: (nullable): a cancellable
 * @callback: called with the inhibitor
 * @user_data: data for @callback
 *
 * Takes a delay inhibitor on sleep; closing the returned stream releases it.
 */
void
shell_login_manager_inhibit (ShellLoginManager   *self,
                             const char          *reason,
                             GCancellable        *cancellable,
                             GAsyncReadyCallback  callback,
                             gpointer             user_data)
{
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  g_task_set_source_tag (task, shell_login_manager_inhibit);
  if (!self->have_systemd)
    {
      g_task_return_pointer (task, NULL, NULL);
      g_object_unref (task);
      return;
    }
  g_task_set_task_data (task, g_strdup (reason), g_free);
  with_manager (self, task, inhibit_step);
}

/**
 * shell_login_manager_inhibit_finish:
 * @self: the login manager
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the inhibitor, or %NULL without logind
 */
GInputStream *
shell_login_manager_inhibit_finish (ShellLoginManager  *self,
                                    GAsyncResult       *result,
                                    GError            **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* Display manager */

static gboolean
version_at_least (const char *required, const char *reference)
{
  g_auto (GStrv) req = g_strsplit (required, ".", -1);
  g_auto (GStrv) ref = g_strsplit (reference, ".", -1);

  for (int i = 0; req[i]; i++)
    {
      int a = atoi (req[i]);
      int b = ref[i] ? atoi (ref[i]) : 0;

      if (a != b)
        return a < b;
      if (!ref[i])
        break;
    }
  return TRUE;
}

/**
 * shell_login_manager_can_lock:
 *
 * Returns: whether a display manager able to unlock sessions is running
 */
gboolean
shell_login_manager_can_lock (void)
{
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GVariant) version = NULL;

  if (!bus)
    return FALSE;

  ret = g_dbus_connection_call_sync (bus, "org.gnome.DisplayManager",
                                     "/org/gnome/DisplayManager/Manager",
                                     "org.freedesktop.DBus.Properties", "Get",
                                     g_variant_new ("(ss)", "org.gnome.DisplayManager.Manager",
                                                    "Version"),
                                     G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE,
                                     -1, NULL, NULL);
  if (!ret)
    return FALSE;

  g_variant_get (ret, "(v)", &version);
  if (!g_variant_is_of_type (version, G_VARIANT_TYPE_STRING))
    return FALSE;

  return have_systemd () && version_at_least ("3.5.91", g_variant_get_string (version, NULL));
}

static void
on_registered (GObject      *source,
               GAsyncResult *res,
               gpointer      data)
{
  const char *method = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);

  if (ret)
    return;

  if (g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD))
    g_message ("Not calling %s(): method not exported, GDM too old?", method);
  else
    g_message ("Error %s with GDM: %s",
               g_str_equal (method, "RegisterSession") ? "registering session"
                                                       : "registering display",
               error->message);
}

static void
register_with_gdm (const char *method)
{
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);

  if (!bus)
    return;

  g_dbus_connection_call (bus, "org.gnome.DisplayManager",
                          "/org/gnome/DisplayManager/Manager",
                          "org.gnome.DisplayManager.Manager", method,
                          NULL, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                          on_registered, (gpointer) method);
}

/**
 * shell_login_manager_register_session_with_gdm:
 *
 * Tells the display manager that the session is up.
 */
void
shell_login_manager_register_session_with_gdm (void)
{
  g_message ("Registering session with GDM");
  register_with_gdm ("RegisterSession");
}

/**
 * shell_login_manager_register_display_with_gdm:
 *
 * Tells the display manager that the display is up.
 */
void
shell_login_manager_register_display_with_gdm (void)
{
  g_message ("Registering display with GDM");
  register_with_gdm ("RegisterDisplay");
}
