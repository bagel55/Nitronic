/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Thunderbolt: shows when boltd is probing for devices, and enrolls new
 * devices automatically in an unlocked session when polkit allows it.
 * Otherwise it tells the user why a device does not work.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <polkit/polkit.h>

#include "shell-app-system.h"
#include "shell-ease.h"
#include "shell-notification.h"
#include "shell-session-mode.h"
#include "shell-thunderbolt.h"

#define BOLT_DBUS_NAME "org.freedesktop.bolt"
#define BOLT_DBUS_PATH "/org/freedesktop/bolt"
#define BOLT_MANAGER_IFACE "org.freedesktop.bolt1.Manager"
#define BOLT_DEVICE_IFACE "org.freedesktop.bolt1.Device"

struct _ShellThunderboltIndicator
{
  ShellSystemIndicator parent_instance;

  StIcon *indicator;
  GCancellable *cancellable;
  GDBusProxy *manager;
  PolkitPermission *permission;
  ShellNotification *notification;

  GQueue enroll_queue; /* device UIDs */
  gboolean enrolling;
};

G_DEFINE_FINAL_TYPE (ShellThunderboltIndicator, shell_thunderbolt_indicator,
                     SHELL_TYPE_SYSTEM_INDICATOR)

static gboolean
session_unlocked (void)
{
  ShellSessionMode *mode = shell_session_mode_get_default ();

  return !shell_session_mode_get_is_locked (mode) &&
         !shell_session_mode_get_is_greeter (mode);
}

static gboolean
manager_get_bool (GDBusProxy *proxy,
                  const char *name)
{
  g_autoptr (GVariant) value = g_dbus_proxy_get_cached_property (proxy, name);

  return value && g_variant_is_of_type (value, G_VARIANT_TYPE_BOOLEAN) &&
         g_variant_get_boolean (value);
}

static char *
proxy_get_string (GDBusProxy *proxy,
                  const char *name)
{
  g_autoptr (GVariant) value = g_dbus_proxy_get_cached_property (proxy, name);

  if (!value || !g_variant_is_of_type (value, G_VARIANT_TYPE_STRING))
    return NULL;

  return g_variant_dup_string (value, NULL);
}

static void
thunderbolt_sync (ShellThunderboltIndicator *self)
{
  gboolean probing = self->manager && manager_get_bool (self->manager, "Probing");

  st_icon_set_icon_name (self->indicator,
                         probing ? "thunderbolt-acquiring-symbolic"
                                 : "thunderbolt-symbolic");
  shell_actor_set_visible (CLUTTER_ACTOR (self->indicator),
                             probing && session_unlocked ());
}

static void
on_notification_activated (ShellNotification *notification)
{
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (),
                                               "gnome-thunderbolt-panel.desktop");

  if (app)
    shell_app_activate (app);
}

static void
on_notification_destroy (ShellNotification         *notification,
                         guint                      reason,
                         ShellThunderboltIndicator *self)
{
  if (self->notification == notification)
    g_clear_object (&self->notification);
}

static void
notify_user (ShellThunderboltIndicator *self,
             const char                *title,
             const char                *body)
{
  ShellNotificationSource *source;

  if (self->notification)
    shell_notification_destroy (self->notification,
                                SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);

  source = shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  self->notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                                     "source", source,
                                     "title", title,
                                     "body", body,
                                     "icon-name", "thunderbolt-symbolic",
                                     "urgency", SHELL_NOTIFICATION_URGENCY_HIGH,
                                     NULL);
  g_signal_connect (self->notification, "activated",
                    G_CALLBACK (on_notification_activated), NULL);
  g_signal_connect_object (self->notification, "destroy",
                           G_CALLBACK (on_notification_destroy), self, 0);
  shell_notification_source_add_notification (source, self->notification);
}

static void enroll_next (ShellThunderboltIndicator *self);

static void
on_enrolled (GObject      *object,
             GAsyncResult *result,
             gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = NULL;
  ShellThunderboltIndicator *self;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (object), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_THUNDERBOLT_INDICATOR (user_data);

  if (error)
    {
      g_autofree char *body = NULL;

      g_dbus_error_strip_remote_error (error);
      body = g_strdup_printf (_("Could not authorize the Thunderbolt device: %s"),
                              error->message);
      notify_user (self, _("Thunderbolt authorization error"), body);
    }

  self->enrolling = FALSE;
  enroll_next (self);
}

/* Devices are enrolled one at a time, in the order they appeared. */
static void
enroll_next (ShellThunderboltIndicator *self)
{
  g_autofree char *uid = NULL;

  if (self->enrolling || !self->manager)
    return;

  uid = g_queue_pop_head (&self->enroll_queue);
  if (!uid)
    return;

  self->enrolling = TRUE;
  g_dbus_proxy_call (self->manager, "EnrollDevice",
                     g_variant_new ("(sss)", uid, "default", "none"),
                     G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable,
                     on_enrolled, self);
}

static gboolean
auth_enabled (ShellThunderboltIndicator *self)
{
  g_autofree char *auth_mode = proxy_get_string (self->manager, "AuthMode");
  g_auto (GStrv) modes = NULL;

  if (!auth_mode)
    return FALSE;

  modes = g_strsplit (auth_mode, "|", -1);
  return g_strv_contains ((const char * const *) modes, "enabled");
}

static void
on_device_proxy (GObject      *object,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusProxy) device = NULL;
  g_autofree char *status = NULL;
  g_autofree char *name = NULL;
  ShellThunderboltIndicator *self;
  gboolean unlocked, allowed;

  device = g_dbus_proxy_new_finish (result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_THUNDERBOLT_INDICATOR (user_data);
  if (!device)
    {
      g_warning ("Failed to get Thunderbolt device: %s", error->message);
      return;
    }

  /* boltd announces devices it does not know yet; known ones are the
   * user's business. */
  status = proxy_get_string (device, "Status");
  if (g_strcmp0 (status, "connected") != 0)
    return;

  /* Authorizing only fails when the daemon has it disabled */
  if (!self->manager || !auth_enabled (self))
    return;

  unlocked = session_unlocked ();
  allowed = self->permission && g_permission_get_allowed (G_PERMISSION (self->permission));
  name = proxy_get_string (device, "Name");

  g_message ("thunderbolt: [%s] auto enrollment: %s (allowed: %s)",
             name ? name : "", unlocked && allowed ? "yes" : "no",
             allowed ? "yes" : "no");

  if (unlocked && allowed)
    {
      g_queue_push_tail (&self->enroll_queue, proxy_get_string (device, "Uid"));
      enroll_next (self);
    }
  else if (!unlocked)
    {
      notify_user (self, _("Unknown Thunderbolt device"),
                   _("New device has been detected while you were away. Please disconnect and reconnect the device to start using it."));
    }
  else
    {
      notify_user (self, _("Unauthorized Thunderbolt device"),
                   _("New device has been detected and needs to be authorized by an administrator"));
    }
}

static void
on_manager_signal (GDBusProxy                *proxy,
                   const char                *sender_name,
                   const char                *signal_name,
                   GVariant                  *parameters,
                   ShellThunderboltIndicator *self)
{
  const char *path;

  if (g_strcmp0 (signal_name, "DeviceAdded") != 0 ||
      !g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(o)")))
    return;

  g_variant_get (parameters, "(&o)", &path);
  g_dbus_proxy_new (g_dbus_proxy_get_connection (proxy),
                    G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START |
                    G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS,
                    NULL, BOLT_DBUS_NAME, path, BOLT_DEVICE_IFACE,
                    self->cancellable, on_device_proxy, self);
}

static void
on_manager_properties_changed (GDBusProxy                *proxy,
                               GVariant                  *changed,
                               GStrv                      invalidated,
                               ShellThunderboltIndicator *self)
{
  thunderbolt_sync (self);
}

static void
on_manager_proxy (GObject      *object,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy;
  ShellThunderboltIndicator *self;

  proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_THUNDERBOLT_INDICATOR (user_data);
  if (!proxy)
    {
      g_message ("error creating bolt proxy: %s", error->message);
      return;
    }

  self->manager = proxy;
  g_signal_connect_object (proxy, "g-signal",
                           G_CALLBACK (on_manager_signal), self, 0);
  g_signal_connect_object (proxy, "g-properties-changed",
                           G_CALLBACK (on_manager_properties_changed), self, 0);
  thunderbolt_sync (self);
}

static void
on_permission (GObject      *object,
               GAsyncResult *result,
               gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GPermission *permission;

  permission = polkit_permission_new_finish (result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (!permission)
    {
      g_message ("Failed to get PolKit permission: %s", error->message);
      return;
    }

  SHELL_THUNDERBOLT_INDICATOR (user_data)->permission = POLKIT_PERMISSION (permission);
}

static void
shell_thunderbolt_indicator_dispose (GObject *object)
{
  ShellThunderboltIndicator *self = SHELL_THUNDERBOLT_INDICATOR (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->manager);
  g_clear_object (&self->permission);
  g_clear_object (&self->notification);
  g_queue_clear_full (&self->enroll_queue, g_free);

  G_OBJECT_CLASS (shell_thunderbolt_indicator_parent_class)->dispose (object);
}

static void
shell_thunderbolt_indicator_class_init (ShellThunderboltIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_thunderbolt_indicator_dispose;
}

static void
shell_thunderbolt_indicator_init (ShellThunderboltIndicator *self)
{
  self->cancellable = g_cancellable_new ();
  g_queue_init (&self->enroll_queue);

  self->indicator = shell_system_indicator_add_indicator (SHELL_SYSTEM_INDICATOR (self));
  st_icon_set_icon_name (self->indicator, "thunderbolt-symbolic");

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (thunderbolt_sync), self, G_CONNECT_SWAPPED);
  thunderbolt_sync (self);

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM,
                            G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
                            NULL, BOLT_DBUS_NAME, BOLT_DBUS_PATH,
                            BOLT_MANAGER_IFACE, self->cancellable,
                            on_manager_proxy, self);
  polkit_permission_new ("org.freedesktop.bolt.enroll", NULL, self->cancellable,
                         on_permission, self);
}

ShellThunderboltIndicator *
shell_thunderbolt_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_THUNDERBOLT_INDICATOR, NULL);
}
