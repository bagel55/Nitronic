/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * The notification servers: org.freedesktop.Notifications (reached through
 * the notifications D-Bus service, which adds the sender's name and pid)
 * and org.gtk.Notifications, whose notifications are kept across restarts.
 */

#include "config.h"

#include <string.h>

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gi18n-lib.h>

#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-notification.h"
#include "shell-notification-daemon.h"
#include "shell-util.h"
#include "shell-window-tracker.h"

#define FDO_PATH "/org/freedesktop/Notifications"
#define FDO_IFACE "org.freedesktop.Notifications"
#define GTK_NAME "org.gtk.Notifications"
#define GTK_PATH "/org/gtk/Notifications"
#define GTK_IFACE "org.gtk.Notifications"

#define NOTIFICATION_SERIALIZED_NAME "notifications"
#define NOTIFICATION_SERIALIZED_FORMAT "a(sa(sv))"

typedef enum
{
  CLOSED_REASON_EXPIRED = 1,
  CLOSED_REASON_DISMISSED = 2,
  CLOSED_REASON_APP_CLOSED = 3,
  CLOSED_REASON_UNDEFINED = 4,
} ClosedReason;

typedef enum
{
  FDO_URGENCY_LOW = 0,
  FDO_URGENCY_NORMAL = 1,
  FDO_URGENCY_CRITICAL = 2,
} FdoUrgency;

static const char fdo_xml[] =
  "<node>"
  "  <interface name='org.freedesktop.Notifications'>"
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
  "    <method name='CloseNotification'>"
  "      <arg type='u' direction='in'/>"
  "    </method>"
  "    <method name='GetCapabilities'>"
  "      <arg type='as' direction='out'/>"
  "    </method>"
  "    <method name='GetServerInformation'>"
  "      <arg type='s' direction='out'/>"
  "      <arg type='s' direction='out'/>"
  "      <arg type='s' direction='out'/>"
  "      <arg type='s' direction='out'/>"
  "    </method>"
  "    <signal name='NotificationClosed'>"
  "      <arg type='u'/>"
  "      <arg type='u'/>"
  "    </signal>"
  "    <signal name='ActionInvoked'>"
  "      <arg type='u'/>"
  "      <arg type='s'/>"
  "    </signal>"
  "    <signal name='ActivationToken'>"
  "      <arg type='u'/>"
  "      <arg type='s'/>"
  "    </signal>"
  "  </interface>"
  "</node>";

static const char gtk_xml[] =
  "<node>"
  "  <interface name='org.gtk.Notifications'>"
  "    <method name='AddNotification'>"
  "      <arg name='app_id' type='s' direction='in'/>"
  "      <arg name='id' type='s' direction='in'/>"
  "      <arg name='notification' type='a{sv}' direction='in'/>"
  "    </method>"
  "    <method name='RemoveNotification'>"
  "      <arg name='app_id' type='s' direction='in'/>"
  "      <arg name='id' type='s' direction='in'/>"
  "    </method>"
  "    <signal name='ActionInvoked'>"
  "      <arg name='app_id' type='s'/>"
  "      <arg name='id' type='s'/>"
  "      <arg name='action' type='s'/>"
  "      <arg name='parameter' type='av'/>"
  "      <arg name='platform_data' type='a{sv}'/>"
  "    </signal>"
  "  </interface>"
  "</node>";

static GQuark
notification_error_quark (void)
{
  static GQuark quark = 0;

  if (!quark)
    {
      quark = g_quark_from_static_string ("shell-notifications-error");
      g_dbus_error_register_error (quark, 0, "org.gtk.Notifications.Error.InvalidApp");
    }

  return quark;
}

static void
leave_menus (void)
{
  g_signal_emit_by_name (shell_global_get (), "launching-from-menu");
}

static char *
get_activation_token (GAppInfo *info)
{
  g_autoptr (GAppLaunchContext) context =
    G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (shell_global_get (), 0, -1));

  return g_app_launch_context_get_startup_notify_id (context, info, NULL);
}

/* FdoSource: notifications of one app or process */

#define SHELL_TYPE_FDO_SOURCE (shell_fdo_source_get_type ())
G_DECLARE_FINAL_TYPE (ShellFdoSource, shell_fdo_source, SHELL, FDO_SOURCE, ShellNotificationSource)

struct _ShellFdoSource
{
  ShellNotificationSource parent_instance;

  ShellApp *app;
  guint name_watcher_id;
};

G_DEFINE_FINAL_TYPE (ShellFdoSource, shell_fdo_source, SHELL_TYPE_NOTIFICATION_SOURCE)

static void
shell_fdo_source_open_app (ShellFdoSource *self)
{
  if (!self->app)
    return;

  shell_app_activate (self->app);
  leave_menus ();
}

static void
shell_fdo_source_open (ShellNotificationSource *source)
{
  shell_fdo_source_open_app (SHELL_FDO_SOURCE (source));
  shell_notification_source_destroy_non_resident_notifications (source);
}

static void
on_sender_vanished (GDBusConnection *connection,
                    const char      *name,
                    gpointer         user_data)
{
  ShellFdoSource *self = user_data;

  /* The sender going away usually means its tray icon went away, which is
   * handled elsewhere; and "notify-send" quits right away, so only sources
   * of apps go with their sender. */
  if (self->app)
    shell_notification_source_destroy (SHELL_NOTIFICATION_SOURCE (self),
                                       SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
}

static void
on_fdo_source_destroy (ShellFdoSource *self)
{
  if (self->name_watcher_id)
    {
      g_bus_unwatch_name (self->name_watcher_id);
      self->name_watcher_id = 0;
    }
}

static void
shell_fdo_source_dispose (GObject *object)
{
  ShellFdoSource *self = SHELL_FDO_SOURCE (object);

  on_fdo_source_destroy (self);
  g_clear_object (&self->app);

  G_OBJECT_CLASS (shell_fdo_source_parent_class)->dispose (object);
}

static void
shell_fdo_source_class_init (ShellFdoSourceClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_fdo_source_dispose;
  SHELL_NOTIFICATION_SOURCE_CLASS (klass)->open = shell_fdo_source_open;
}

static void
shell_fdo_source_init (ShellFdoSource *self)
{
}

static ShellFdoSource *
shell_fdo_source_new (const char *sender,
                      ShellApp   *app)
{
  g_autoptr (ShellNotificationPolicy) policy = shell_notification_policy_new_for_app (app);
  ShellFdoSource *self = g_object_new (SHELL_TYPE_FDO_SOURCE,
                                       "policy", policy,
                                       "title", app ? shell_app_get_name (app) : NULL,
                                       "icon", app ? shell_app_get_icon (app) : NULL,
                                       NULL);

  g_set_object (&self->app, app);

  if (sender && *sender)
    self->name_watcher_id = g_bus_watch_name (G_BUS_TYPE_SESSION, sender,
                                              G_BUS_NAME_WATCHER_FLAGS_NONE,
                                              NULL, on_sender_vanished, self, NULL);

  g_signal_connect (self, "destroy", G_CALLBACK (on_fdo_source_destroy), NULL);
  return self;
}

static void
shell_fdo_source_process_notification (ShellFdoSource    *self,
                                       ShellNotification *notification,
                                       const char        *app_name,
                                       GIcon             *app_icon)
{
  ShellWindowTracker *tracker = shell_window_tracker_get_default ();

  if (!self->app && app_name && *app_name)
    shell_message_source_set_title (SHELL_MESSAGE_SOURCE (self), app_name);

  if (!self->app && app_icon)
    shell_message_source_set_icon (SHELL_MESSAGE_SOURCE (self), app_icon);

  /* Don't show a banner for a resident notification of the focused app */
  if (shell_notification_get_resident (notification) && self->app &&
      shell_window_tracker_get_focus_app (tracker) == self->app)
    shell_notification_set_acknowledged (notification, TRUE);

  shell_notification_source_add_notification (SHELL_NOTIFICATION_SOURCE (self), notification);
}

/* The FDO server */

typedef struct
{
  GDBusConnection *connection;
  guint registration_id;

  GHashTable *sources_for_app;      /* ShellApp → ShellFdoSource */
  GHashTable *sources_for_pid_name; /* "pid name" → ShellFdoSource */
  GHashTable *notifications;        /* id → ShellNotification */
  guint next_id;
} FdoDaemon;

typedef struct
{
  FdoDaemon *daemon;
  guint id;
  char *sender;
} FdoNotificationData;

static void
fdo_notification_data_free (gpointer data)
{
  FdoNotificationData *fdo = data;

  g_free (fdo->sender);
  g_free (fdo);
}

static void
fdo_emit (FdoDaemon  *daemon,
          const char *destination,
          const char *signal_name,
          GVariant   *parameters)
{
  g_dbus_connection_emit_signal (daemon->connection, destination, FDO_PATH, FDO_IFACE,
                                 signal_name, parameters, NULL);
}

static GIcon *
icon_for_string (const char *icon)
{
  g_autoptr (GFile) file = NULL;

  if (!icon || !*icon)
    return NULL;

  if (g_str_has_prefix (icon, "file://"))
    file = g_file_new_for_uri (icon);
  else if (icon[0] == '/')
    file = g_file_new_for_path (icon);
  else
    return g_themed_icon_new (icon);

  return g_file_icon_new (file);
}

static GIcon *
image_for_hints (GVariantDict *hints)
{
  g_autoptr (GVariant) data = NULL;
  const char *path = NULL;

  data = g_variant_dict_lookup_value (hints, "image-data", G_VARIANT_TYPE ("(iiibiiay)"));
  if (data)
    {
      g_autoptr (GVariant) bytes = NULL;
      gint32 width, height, rowstride, bits_per_sample, n_channels;
      gboolean has_alpha;
      gsize len;
      const guchar *pixels;

      g_variant_get (data, "(iiibii@ay)", &width, &height, &rowstride, &has_alpha,
                     &bits_per_sample, &n_channels, &bytes);
      pixels = g_variant_get_fixed_array (bytes, &len, 1);

      {
        guchar *copy = g_memdup2 (pixels, len);
        GdkPixbuf *pixbuf = shell_util_create_pixbuf_from_data (copy, len, GDK_COLORSPACE_RGB,
                                                                has_alpha, bits_per_sample,
                                                                width, height, rowstride);

        /* The pixbuf owns the copy, unless the data was invalid */
        if (!pixbuf)
          g_free (copy);
        return G_ICON (pixbuf);
      }
    }

  if (g_variant_dict_lookup (hints, "image-path", "&s", &path))
    return icon_for_string (path);

  return NULL;
}

/* Hints under the names of older versions of the spec */
static void
normalize_hints (GVariantDict *hints)
{
  g_autoptr (GVariant) value = NULL;

  if (!g_variant_dict_contains (hints, "image-path") &&
      (value = g_variant_dict_lookup_value (hints, "image_path", NULL)))
    g_variant_dict_insert_value (hints, "image-path", value);
  g_clear_pointer (&value, g_variant_unref);

  if (!g_variant_dict_contains (hints, "image-data"))
    {
      if ((value = g_variant_dict_lookup_value (hints, "image_data", NULL)))
        g_variant_dict_insert_value (hints, "image-data", value);
      else if (!g_variant_dict_contains (hints, "image-path") &&
               (value = g_variant_dict_lookup_value (hints, "icon_data", NULL)))
        g_variant_dict_insert_value (hints, "image-data", value);
    }
}

static ShellApp *
fdo_get_app (guint32     pid,
             const char *app_id,
             const char *app_name)
{
  ShellAppSystem *app_system = shell_app_system_get_default ();
  ShellApp *app = NULL;

  if (pid)
    app = shell_window_tracker_get_app_from_pid (shell_window_tracker_get_default (), pid);

  if (!app && app_id)
    {
      g_autofree char *desktop_id = g_strconcat (app_id, ".desktop", NULL);

      app = shell_app_system_lookup_app (app_system, desktop_id);
    }

  if (!app)
    {
      g_autofree char *desktop_id = g_strconcat (app_name, ".desktop", NULL);

      app = shell_app_system_lookup_app (app_system, desktop_id);
    }

  return app;
}

static void
on_source_for_app_destroy (ShellNotificationSource *source,
                           guint                    reason,
                           FdoDaemon               *daemon)
{
  g_hash_table_remove (daemon->sources_for_app, SHELL_FDO_SOURCE (source)->app);
}

static void
on_source_for_pid_destroy (ShellNotificationSource *source,
                           guint                    reason,
                           FdoDaemon               *daemon)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, daemon->sources_for_pid_name);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      if (value == source)
        {
          g_hash_table_iter_remove (&iter);
          break;
        }
    }
}

static ShellFdoSource *
fdo_get_source_for_app (FdoDaemon  *daemon,
                        const char *sender,
                        ShellApp   *app)
{
  ShellFdoSource *source = g_hash_table_lookup (daemon->sources_for_app, app);

  if (source)
    return source;

  source = shell_fdo_source_new (sender, app);
  g_hash_table_insert (daemon->sources_for_app, app, source);
  g_signal_connect (source, "destroy", G_CALLBACK (on_source_for_app_destroy), daemon);

  shell_notification_manager_add (shell_notification_manager_get_default (),
                                  SHELL_NOTIFICATION_SOURCE (source));
  g_object_unref (source);
  return source;
}

static ShellFdoSource *
fdo_get_source_for_pid_and_name (FdoDaemon  *daemon,
                                 const char *sender,
                                 guint32     pid,
                                 const char *app_name)
{
  g_autofree char *key = g_strdup_printf ("%u%s", pid, app_name);
  ShellFdoSource *source = g_hash_table_lookup (daemon->sources_for_pid_name, key);

  if (source)
    return source;

  source = shell_fdo_source_new (sender, NULL);

  /* A pid alone identifies an app; "" is a valid app name */
  if (pid)
    {
      g_hash_table_insert (daemon->sources_for_pid_name, g_steal_pointer (&key), source);
      g_signal_connect (source, "destroy", G_CALLBACK (on_source_for_pid_destroy), daemon);
    }

  shell_notification_manager_add (shell_notification_manager_get_default (),
                                  SHELL_NOTIFICATION_SOURCE (source));
  g_object_unref (source);
  return source;
}

static void
on_fdo_notification_destroy (ShellNotification   *notification,
                             guint                reason,
                             FdoNotificationData *data)
{
  ClosedReason closed_reason;

  g_hash_table_remove (data->daemon->notifications, GUINT_TO_POINTER (data->id));

  switch (reason)
    {
    case SHELL_NOTIFICATION_DESTROYED_REASON_EXPIRED:
      closed_reason = CLOSED_REASON_EXPIRED;
      break;
    case SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED:
      closed_reason = CLOSED_REASON_DISMISSED;
      break;
    case SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED:
      closed_reason = CLOSED_REASON_APP_CLOSED;
      break;
    default:
      closed_reason = CLOSED_REASON_UNDEFINED;
      break;
    }

  fdo_emit (data->daemon, data->sender, "NotificationClosed",
            g_variant_new ("(uu)", data->id, closed_reason));
}

typedef struct
{
  FdoDaemon *daemon;
  ShellFdoSource *source; /* weak */
  guint id;
  char *sender;
  char *action;
} FdoAction;

static void
fdo_action_free (gpointer data)
{
  FdoAction *action = data;

  g_clear_weak_pointer (&action->source);
  g_free (action->sender);
  g_free (action->action);
  g_free (action);
}

static FdoAction *
fdo_action_new (FdoDaemon      *daemon,
                ShellFdoSource *source,
                guint           id,
                const char     *sender,
                const char     *action_id)
{
  FdoAction *action = g_new0 (FdoAction, 1);

  action->daemon = daemon;
  g_set_weak_pointer (&action->source, source);
  action->id = id;
  action->sender = g_strdup (sender);
  action->action = g_strdup (action_id);
  return action;
}

static void
fdo_action_invoke (FdoAction *action)
{
  g_autofree char *token = get_activation_token (NULL);

  fdo_emit (action->daemon, action->sender, "ActivationToken",
            g_variant_new ("(us)", action->id, token ? token : ""));
  fdo_emit (action->daemon, action->sender, "ActionInvoked",
            g_variant_new ("(us)", action->id, action->action));
}

static void
on_fdo_default_activated (ShellNotification *notification,
                          FdoAction         *action)
{
  fdo_action_invoke (action);
}

static void
on_fdo_open_source (ShellNotification *notification,
                    FdoAction         *action)
{
  if (action->source)
    shell_notification_source_open (SHELL_NOTIFICATION_SOURCE (action->source));
}

static void
fdo_notify (FdoDaemon             *daemon,
            GVariant              *parameters,
            GDBusMethodInvocation *invocation)
{
  g_autoptr (GVariant) hints_variant = NULL;
  g_auto (GVariantDict) hints;
  g_autofree const char **actions = NULL;
  g_autoptr (GIcon) gicon = NULL;
  g_autoptr (GIcon) source_icon = NULL;
  g_autoptr (GFile) sound_file = NULL;
  g_autoptr (ShellNotificationSound) sound = NULL;
  const char *app_name, *app_icon, *summary, *body;
  const char *sound_name = NULL, *sound_path = NULL, *privacy_scope = "user";
  const char *sender = invocation ? g_dbus_method_invocation_get_sender (invocation) : NULL;
  ShellNotification *notification;
  ShellFdoSource *source;
  gboolean has_default_action = FALSE;
  gboolean resident = FALSE, is_transient = FALSE;
  guint32 replaces_id, id;
  guchar urgency = FDO_URGENCY_NORMAL;
  gint32 timeout;
  guint i;

  g_variant_get (parameters, "(&su&s&s&s^a&s@a{sv}i)",
                 &app_name, &replaces_id, &app_icon, &summary, &body,
                 &actions, &hints_variant, &timeout);

  g_variant_dict_init (&hints, hints_variant);
  normalize_hints (&hints);

  notification = replaces_id != 0
    ? g_hash_table_lookup (daemon->notifications, GUINT_TO_POINTER (replaces_id))
    : NULL;

  if (notification)
    {
      source = SHELL_FDO_SOURCE (shell_notification_get_source (notification));
      id = replaces_id;
    }
  else
    {
      FdoNotificationData *data;
      const char *shell_sender = NULL, *app_id = NULL;
      guint32 pid = 0;
      ShellApp *app;

      g_variant_dict_lookup (&hints, "x-shell-sender", "&s", &shell_sender);
      g_variant_dict_lookup (&hints, "x-shell-sender-pid", "u", &pid);
      g_variant_dict_lookup (&hints, "desktop-entry", "&s", &app_id);

      app = fdo_get_app (pid, app_id, app_name);

      id = daemon->next_id++;
      source = app
        ? fdo_get_source_for_app (daemon, shell_sender, app)
        : fdo_get_source_for_pid_and_name (daemon, shell_sender, pid, app_name);

      notification = shell_notification_new (SHELL_NOTIFICATION_SOURCE (source));
      g_hash_table_insert (daemon->notifications, GUINT_TO_POINTER (id), notification);

      data = g_new0 (FdoNotificationData, 1);
      data->daemon = daemon;
      data->id = id;
      data->sender = g_strdup (sender);
      g_signal_connect_data (notification, "destroy",
                             G_CALLBACK (on_fdo_notification_destroy), data,
                             (GClosureNotify) fdo_notification_data_free, 0);
    }

  gicon = image_for_hints (&hints);

  if (g_variant_dict_lookup (&hints, "sound-file", "&s", &sound_path))
    sound_file = g_file_new_for_path (sound_path);
  g_variant_dict_lookup (&hints, "sound-name", "&s", &sound_name);
  sound = shell_notification_sound_new (sound_file, sound_name);

  g_object_set (notification,
                "title", summary,
                "body", body,
                "gicon", gicon,
                "use-body-markup", TRUE,
                "sound", sound,
                "acknowledged", FALSE,
                NULL);
  shell_notification_clear_actions (notification);

  /* Handlers of the previous version of this notification */
  g_signal_handlers_disconnect_matched (notification, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                        on_fdo_default_activated, NULL);
  g_signal_handlers_disconnect_matched (notification, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                        on_fdo_open_source, NULL);

  for (i = 0; actions[i] && actions[i + 1]; i += 2)
    {
      const char *action_id = actions[i];
      const char *label = actions[i + 1];

      if (g_str_equal (action_id, "default"))
        {
          has_default_action = TRUE;
          continue;
        }

      shell_notification_add_action (notification, label,
                                     (ShellNotificationActionFunc) fdo_action_invoke,
                                     fdo_action_new (daemon, source, id, sender, action_id),
                                     fdo_action_free);
    }

  if (has_default_action)
    g_signal_connect_data (notification, "activated", G_CALLBACK (on_fdo_default_activated),
                           fdo_action_new (daemon, source, id, sender, "default"),
                           (GClosureNotify) fdo_action_free, 0);
  else
    g_signal_connect_data (notification, "activated", G_CALLBACK (on_fdo_open_source),
                           fdo_action_new (daemon, source, id, sender, NULL),
                           (GClosureNotify) fdo_action_free, 0);

  /* The spec says byte; some clients send a 32-bit integer */
  {
    g_autoptr (GVariant) value = g_variant_dict_lookup_value (&hints, "urgency", NULL);

    if (value && g_variant_is_of_type (value, G_VARIANT_TYPE_BYTE))
      urgency = g_variant_get_byte (value);
    else if (value && g_variant_is_of_type (value, G_VARIANT_TYPE_INT32))
      urgency = CLAMP (g_variant_get_int32 (value), 0, G_MAXUINT8);
    else if (value && g_variant_is_of_type (value, G_VARIANT_TYPE_UINT32))
      urgency = MIN (g_variant_get_uint32 (value), G_MAXUINT8);
  }
  switch (urgency)
    {
    case FDO_URGENCY_LOW:
      shell_notification_set_urgency (notification, SHELL_NOTIFICATION_URGENCY_LOW);
      break;
    case FDO_URGENCY_NORMAL:
      shell_notification_set_urgency (notification, SHELL_NOTIFICATION_URGENCY_NORMAL);
      break;
    case FDO_URGENCY_CRITICAL:
      shell_notification_set_urgency (notification, SHELL_NOTIFICATION_URGENCY_CRITICAL);
      break;
    default:
      break;
    }

  g_variant_dict_lookup (&hints, "resident", "b", &resident);
  shell_notification_set_resident (notification, resident);
  g_variant_dict_lookup (&hints, "transient", "b", &is_transient);
  shell_notification_set_is_transient (notification, is_transient);

  g_variant_dict_lookup (&hints, "x-gnome-privacy-scope", "&s", &privacy_scope);
  shell_notification_set_privacy_scope (notification,
                                        g_strcmp0 (privacy_scope, "system") == 0
                                        ? SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM
                                        : SHELL_NOTIFICATION_PRIVACY_SCOPE_USER);

  /* The app icon is the fallback for sources without an app */
  if (!source->app)
    source_icon = icon_for_string (app_icon);
  shell_fdo_source_process_notification (source, notification, app_name, source_icon);

  g_dbus_method_invocation_return_value (invocation, g_variant_new ("(u)", id));
}

static void
fdo_method_call (GDBusConnection       *connection,
                 const char            *sender,
                 const char            *object_path,
                 const char            *interface_name,
                 const char            *method_name,
                 GVariant              *parameters,
                 GDBusMethodInvocation *invocation,
                 gpointer               user_data)
{
  FdoDaemon *daemon = user_data;

  if (g_str_equal (method_name, "Notify"))
    {
      fdo_notify (daemon, parameters, invocation);
    }
  else if (g_str_equal (method_name, "CloseNotification"))
    {
      ShellNotification *notification;
      guint32 id;

      g_variant_get (parameters, "(u)", &id);
      notification = g_hash_table_lookup (daemon->notifications, GUINT_TO_POINTER (id));
      if (notification)
        shell_notification_destroy (notification, SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method_name, "GetCapabilities"))
    {
      const char *capabilities[] = {
        "actions",
        "body",
        "body-markup",
        "icon-static",
        "persistence",
        "sound",
        NULL
      };

      g_dbus_method_invocation_return_value (invocation,
                                             g_variant_new ("(^as)", capabilities));
    }
  else if (g_str_equal (method_name, "GetServerInformation"))
    {
      g_dbus_method_invocation_return_value (invocation,
                                             g_variant_new ("(ssss)", GETTEXT_PACKAGE, "Nitronic",
                                                            PACKAGE_VERSION, "1.2"));
    }
}

static const GDBusInterfaceVTable fdo_vtable = { fdo_method_call, NULL, NULL, { 0 } };

static void
fdo_daemon_free (FdoDaemon *daemon)
{
  GHashTableIter iter;
  gpointer notification;

  g_hash_table_iter_init (&iter, daemon->notifications);
  while (g_hash_table_iter_next (&iter, NULL, &notification))
    g_signal_handlers_disconnect_matched (notification, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                          on_fdo_notification_destroy, NULL);

  if (daemon->registration_id)
    g_dbus_connection_unregister_object (daemon->connection, daemon->registration_id);
  g_clear_object (&daemon->connection);
  g_clear_pointer (&daemon->sources_for_app, g_hash_table_unref);
  g_clear_pointer (&daemon->sources_for_pid_name, g_hash_table_unref);
  g_clear_pointer (&daemon->notifications, g_hash_table_unref);
  g_free (daemon);
}

static FdoDaemon *
fdo_daemon_new (GDBusConnection *connection)
{
  g_autoptr (GDBusNodeInfo) info = g_dbus_node_info_new_for_xml (fdo_xml, NULL);
  g_autoptr (GError) error = NULL;
  FdoDaemon *daemon = g_new0 (FdoDaemon, 1);

  daemon->connection = g_object_ref (connection);
  daemon->sources_for_app = g_hash_table_new (NULL, NULL);
  daemon->sources_for_pid_name = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  daemon->notifications = g_hash_table_new_full (NULL, NULL, NULL, g_object_unref);
  daemon->next_id = 1;

  daemon->registration_id =
    g_dbus_connection_register_object (connection, FDO_PATH, info->interfaces[0],
                                       &fdo_vtable, daemon, NULL, &error);
  if (!daemon->registration_id)
    g_warning ("Failed to export the notification server: %s", error->message);

  return daemon;
}

/* GtkAppSource and GtkNotification */

typedef struct _GtkDaemon GtkDaemon;

#define SHELL_TYPE_GTK_APP_SOURCE (shell_gtk_app_source_get_type ())
G_DECLARE_FINAL_TYPE (ShellGtkAppSource, shell_gtk_app_source, SHELL, GTK_APP_SOURCE,
                      ShellNotificationSource)

struct _ShellGtkAppSource
{
  ShellNotificationSource parent_instance;

  GtkDaemon *daemon;
  char *app_id;
  ShellApp *app;
  GHashTable *notifications; /* id → ShellGtkNotification */
};

G_DEFINE_FINAL_TYPE (ShellGtkAppSource, shell_gtk_app_source, SHELL_TYPE_NOTIFICATION_SOURCE)

#define SHELL_TYPE_GTK_NOTIFICATION (shell_gtk_notification_get_type ())
G_DECLARE_FINAL_TYPE (ShellGtkNotification, shell_gtk_notification, SHELL, GTK_NOTIFICATION,
                      ShellNotification)

struct _ShellGtkNotification
{
  ShellNotification parent_instance;

  char *id;
  GVariant *serialized;
  char *default_action;
  GVariant *default_action_target;
};

G_DEFINE_FINAL_TYPE (ShellGtkNotification, shell_gtk_notification, SHELL_TYPE_NOTIFICATION)

struct _GtkDaemon
{
  GDBusConnection *connection;
  guint registration_id;
  guint name_id;
  GHashTable *sources; /* app id → ShellGtkAppSource */
  gboolean loading;
};

static void
on_app_action_activated (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  g_autofree char *app_id = user_data;
  g_autoptr (GError) error = NULL;

  if (!shell_app_activate_action_finish (SHELL_APP (source), result, &error))
    g_warning ("Failed to activate action for %s: %s", app_id, error->message);
}

static void
shell_gtk_app_source_activate_action (ShellGtkAppSource *self,
                                      const char        *action_id,
                                      GVariant          *target)
{
  GVariant *params = NULL;

  if (target)
    params = g_variant_new_array (G_VARIANT_TYPE_VARIANT,
                                  (GVariant *[]) { g_variant_new_variant (target) }, 1);

  shell_app_activate_action (self->app, action_id, params, 0, -1, NULL,
                             on_app_action_activated, g_strdup (self->app_id));
}

static void
shell_gtk_app_source_emit_action_invoked (ShellGtkAppSource *self,
                                          const char        *notification_id,
                                          const char        *action_id,
                                          GVariant          *target)
{
  g_autofree char *token = get_activation_token (G_APP_INFO (shell_app_get_app_info (self->app)));
  GVariantBuilder parameter, platform_data;

  g_variant_builder_init (&parameter, G_VARIANT_TYPE ("av"));
  if (target)
    g_variant_builder_add (&parameter, "v", target);

  g_variant_builder_init (&platform_data, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&platform_data, "{sv}", "activation-token",
                         g_variant_new_string (token ? token : ""));

  g_dbus_connection_emit_signal (self->daemon->connection, NULL, GTK_PATH, GTK_IFACE,
                                 "ActionInvoked",
                                 g_variant_new ("(sssava{sv})", self->app_id, notification_id,
                                                action_id, &parameter, &platform_data),
                                 NULL);
}

static void
shell_gtk_notification_activate_action (ShellGtkNotification *self,
                                        const char           *action_id,
                                        GVariant             *target)
{
  ShellGtkAppSource *source =
    SHELL_GTK_APP_SOURCE (shell_notification_get_source (SHELL_NOTIFICATION (self)));

  if (!source)
    return;

  if (g_str_has_prefix (action_id, "app."))
    shell_gtk_app_source_activate_action (source, action_id + strlen ("app."), target);
  else
    shell_gtk_app_source_emit_action_invoked (source, self->id, action_id, target);

  leave_menus ();
}

typedef struct
{
  ShellGtkNotification *notification; /* weak */
  char *action;
  GVariant *target;
} ButtonData;

static void
button_data_free (gpointer data)
{
  ButtonData *button = data;

  g_clear_weak_pointer (&button->notification);
  g_free (button->action);
  g_clear_pointer (&button->target, g_variant_unref);
  g_free (button);
}

static void
on_button_clicked (ButtonData *button)
{
  if (button->notification)
    shell_gtk_notification_activate_action (button->notification, button->action, button->target);
}

static void
shell_gtk_notification_activate (ShellNotification *notification)
{
  ShellGtkNotification *self = SHELL_GTK_NOTIFICATION (notification);

  if (self->default_action)
    shell_gtk_notification_activate_action (self, self->default_action, self->default_action_target);
  else if (shell_notification_get_source (notification))
    shell_notification_source_open (shell_notification_get_source (notification));

  SHELL_NOTIFICATION_CLASS (shell_gtk_notification_parent_class)->activate (notification);
}

static void
shell_gtk_notification_finalize (GObject *object)
{
  ShellGtkNotification *self = SHELL_GTK_NOTIFICATION (object);

  g_free (self->id);
  g_free (self->default_action);
  g_clear_pointer (&self->serialized, g_variant_unref);
  g_clear_pointer (&self->default_action_target, g_variant_unref);

  G_OBJECT_CLASS (shell_gtk_notification_parent_class)->finalize (object);
}

static void
shell_gtk_notification_class_init (ShellGtkNotificationClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_gtk_notification_finalize;
  SHELL_NOTIFICATION_CLASS (klass)->activate = shell_gtk_notification_activate;
}

static void
shell_gtk_notification_init (ShellGtkNotification *self)
{
}

static ShellNotificationUrgency
urgency_for_priority (const char *priority)
{
  if (g_strcmp0 (priority, "low") == 0)
    return SHELL_NOTIFICATION_URGENCY_LOW;
  if (g_strcmp0 (priority, "high") == 0)
    return SHELL_NOTIFICATION_URGENCY_HIGH;
  if (g_strcmp0 (priority, "urgent") == 0)
    return SHELL_NOTIFICATION_URGENCY_CRITICAL;

  return SHELL_NOTIFICATION_URGENCY_NORMAL;
}

static ShellGtkNotification *
shell_gtk_notification_new (ShellGtkAppSource *source,
                            const char        *id,
                            GVariant          *serialized)
{
  ShellGtkNotification *self = g_object_new (SHELL_TYPE_GTK_NOTIFICATION,
                                             "source", source,
                                             NULL);
  ShellNotification *notification = SHELL_NOTIFICATION (self);
  g_autoptr (GVariant) icon = NULL;
  g_autoptr (GVariant) buttons = NULL;
  g_autoptr (GIcon) gicon = NULL;
  g_autoptr (GDateTime) datetime = NULL;
  GVariantDict dict;
  const char *title = NULL, *body = NULL, *priority = NULL, *default_action = NULL;
  gboolean urgent = FALSE;
  gint64 timestamp = 0;

  self->id = g_strdup (id);
  self->serialized = g_variant_ref_sink (serialized);

  g_variant_dict_init (&dict, serialized);

  if (g_variant_dict_lookup (&dict, "priority", "&s", &priority))
    shell_notification_set_urgency (notification, urgency_for_priority (priority));
  else if (g_variant_dict_lookup (&dict, "urgent", "b", &urgent))
    shell_notification_set_urgency (notification, urgent ? SHELL_NOTIFICATION_URGENCY_CRITICAL
                                                         : SHELL_NOTIFICATION_URGENCY_NORMAL);
  else
    shell_notification_set_urgency (notification, SHELL_NOTIFICATION_URGENCY_NORMAL);

  buttons = g_variant_dict_lookup_value (&dict, "buttons", G_VARIANT_TYPE ("aa{sv}"));
  if (buttons)
    {
      GVariantIter iter;
      GVariant *button;

      g_variant_iter_init (&iter, buttons);
      while ((button = g_variant_iter_next_value (&iter)))
        {
          GVariantDict button_dict;
          const char *label = NULL, *action = NULL;

          g_variant_dict_init (&button_dict, button);
          if (g_variant_dict_lookup (&button_dict, "label", "&s", &label) &&
              g_variant_dict_lookup (&button_dict, "action", "&s", &action))
            {
              ButtonData *data = g_new0 (ButtonData, 1);

              g_set_weak_pointer (&data->notification, self);
              data->action = g_strdup (action);
              data->target = g_variant_dict_lookup_value (&button_dict, "target", NULL);
              shell_notification_add_action (notification, label,
                                             (ShellNotificationActionFunc) on_button_clicked,
                                             data, button_data_free);
            }
          g_variant_dict_clear (&button_dict);
          g_variant_unref (button);
        }
    }

  if (g_variant_dict_lookup (&dict, "default-action", "&s", &default_action))
    self->default_action = g_strdup (default_action);
  self->default_action_target = g_variant_dict_lookup_value (&dict, "default-action-target", NULL);

  g_variant_dict_lookup (&dict, "title", "&s", &title);
  g_variant_dict_lookup (&dict, "body", "&s", &body);
  icon = g_variant_dict_lookup_value (&dict, "icon", NULL);
  if (icon)
    gicon = g_icon_deserialize (icon);
  if (g_variant_dict_lookup (&dict, "timestamp", "x", &timestamp))
    datetime = g_date_time_new_from_unix_local (timestamp);

  g_object_set (notification,
                "title", title,
                "body", body,
                "gicon", gicon,
                NULL);
  if (datetime)
    g_object_set (notification, "datetime", datetime, NULL);

  g_variant_dict_clear (&dict);
  return self;
}

static void gtk_daemon_save_notifications (GtkDaemon *daemon);

static void
on_gtk_notification_destroy (ShellGtkNotification *notification,
                             guint                 reason,
                             ShellGtkAppSource    *self)
{
  if (g_hash_table_lookup (self->notifications, notification->id) == notification)
    g_hash_table_remove (self->notifications, notification->id);
}

static void
shell_gtk_app_source_add_notification (ShellNotificationSource *source,
                                       ShellNotification       *notification)
{
  ShellGtkAppSource *self = SHELL_GTK_APP_SOURCE (source);
  ShellGtkNotification *gtk_notification = SHELL_GTK_NOTIFICATION (notification);
  ShellNotification *old = g_hash_table_lookup (self->notifications, gtk_notification->id);

  if (old && old != notification)
    shell_notification_destroy (old, SHELL_NOTIFICATION_DESTROYED_REASON_REPLACED);

  g_signal_connect_object (notification, "destroy",
                           G_CALLBACK (on_gtk_notification_destroy), self, 0);
  g_hash_table_insert (self->notifications, g_strdup (gtk_notification->id), notification);

  SHELL_NOTIFICATION_SOURCE_CLASS (shell_gtk_app_source_parent_class)->add_notification (source,
                                                                                       notification);
}

static void
shell_gtk_app_source_open (ShellNotificationSource *source)
{
  shell_app_activate (SHELL_GTK_APP_SOURCE (source)->app);
  leave_menus ();
}

static void
shell_gtk_app_source_remove_notification (ShellGtkAppSource *self,
                                          const char        *notification_id)
{
  ShellNotification *notification = g_hash_table_lookup (self->notifications, notification_id);

  if (notification)
    shell_notification_destroy (notification, SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
}

static GVariant *
shell_gtk_app_source_serialize (ShellGtkAppSource *self)
{
  GVariantBuilder notifications;
  GHashTableIter iter;
  gpointer key, value;

  g_variant_builder_init (&notifications, G_VARIANT_TYPE ("a(sv)"));
  g_hash_table_iter_init (&iter, self->notifications);
  while (g_hash_table_iter_next (&iter, &key, &value))
    g_variant_builder_add (&notifications, "(sv)", key,
                           SHELL_GTK_NOTIFICATION (value)->serialized);

  return g_variant_new ("(sa(sv))", self->app_id, &notifications);
}

static void
shell_gtk_app_source_finalize (GObject *object)
{
  ShellGtkAppSource *self = SHELL_GTK_APP_SOURCE (object);

  g_free (self->app_id);
  g_clear_object (&self->app);
  g_clear_pointer (&self->notifications, g_hash_table_unref);

  G_OBJECT_CLASS (shell_gtk_app_source_parent_class)->finalize (object);
}

static void
shell_gtk_app_source_class_init (ShellGtkAppSourceClass *klass)
{
  ShellNotificationSourceClass *source_class = SHELL_NOTIFICATION_SOURCE_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = shell_gtk_app_source_finalize;
  source_class->open = shell_gtk_app_source_open;
  source_class->add_notification = shell_gtk_app_source_add_notification;
}

static void
shell_gtk_app_source_init (ShellGtkAppSource *self)
{
  self->notifications = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
}

static ShellGtkAppSource *
shell_gtk_app_source_new (GtkDaemon  *daemon,
                          const char *app_id)
{
  g_autofree char *desktop_id = NULL;
  g_autoptr (ShellNotificationPolicy) policy = NULL;
  ShellGtkAppSource *self;
  ShellApp *app;

  if (!g_application_id_is_valid (app_id))
    return NULL;

  desktop_id = g_strconcat (app_id, ".desktop", NULL);
  app = shell_app_system_lookup_app (shell_app_system_get_default (), desktop_id);
  if (!app)
    return NULL;

  policy = shell_notification_policy_new_for_application (app_id);
  self = g_object_new (SHELL_TYPE_GTK_APP_SOURCE,
                       "title", shell_app_get_name (app),
                       "icon", shell_app_get_icon (app),
                       "policy", policy,
                       NULL);

  self->daemon = daemon;
  self->app_id = g_strdup (app_id);
  self->app = g_object_ref (app);
  return self;
}

/* The GTK server */

static void
on_gtk_source_destroy (ShellGtkAppSource *source,
                       guint              reason,
                       GtkDaemon         *daemon)
{
  g_hash_table_remove (daemon->sources, source->app_id);
  gtk_daemon_save_notifications (daemon);
}

static void
on_gtk_source_count (GtkDaemon *daemon)
{
  gtk_daemon_save_notifications (daemon);
}

static ShellGtkAppSource *
gtk_daemon_ensure_app_source (GtkDaemon  *daemon,
                              const char *app_id)
{
  ShellGtkAppSource *source = g_hash_table_lookup (daemon->sources, app_id);

  if (source)
    return source;

  source = shell_gtk_app_source_new (daemon, app_id);
  if (!source)
    return NULL;

  g_signal_connect (source, "destroy", G_CALLBACK (on_gtk_source_destroy), daemon);
  g_signal_connect_swapped (source, "notify::count", G_CALLBACK (on_gtk_source_count), daemon);
  g_hash_table_insert (daemon->sources, g_strdup (app_id), source);

  shell_notification_manager_add (shell_notification_manager_get_default (),
                                  SHELL_NOTIFICATION_SOURCE (source));
  g_object_unref (source);
  return source;
}

static void
gtk_daemon_save_notifications (GtkDaemon *daemon)
{
  GVariantBuilder sources;
  GHashTableIter iter;
  gpointer source;

  if (daemon->loading)
    return;

  if (g_hash_table_size (daemon->sources) == 0)
    {
      shell_global_set_persistent_state (shell_global_get (), NOTIFICATION_SERIALIZED_NAME, NULL);
      return;
    }

  g_variant_builder_init (&sources, G_VARIANT_TYPE (NOTIFICATION_SERIALIZED_FORMAT));
  g_hash_table_iter_init (&iter, daemon->sources);
  while (g_hash_table_iter_next (&iter, NULL, &source))
    g_variant_builder_add_value (&sources, shell_gtk_app_source_serialize (source));

  shell_global_set_persistent_state (shell_global_get (), NOTIFICATION_SERIALIZED_NAME,
                                     g_variant_builder_end (&sources));
}

static void
gtk_daemon_load_notifications (GtkDaemon *daemon)
{
  g_autoptr (GVariant) value = NULL;
  GVariantIter sources_iter;
  GVariantIter *notifications_iter;
  const char *app_id;

  daemon->loading = TRUE;

  value = shell_global_get_persistent_state (shell_global_get (),
                                             NOTIFICATION_SERIALIZED_FORMAT,
                                             NOTIFICATION_SERIALIZED_NAME);
  if (value)
    {
      g_variant_iter_init (&sources_iter, value);
      while (g_variant_iter_next (&sources_iter, "(&sa(sv))", &app_id, &notifications_iter))
        {
          ShellGtkAppSource *source;
          const char *notification_id;
          GVariant *serialized;

          if (g_variant_iter_n_children (notifications_iter) == 0 ||
              !(source = gtk_daemon_ensure_app_source (daemon, app_id)))
            {
              g_variant_iter_free (notifications_iter);
              continue;
            }

          while (g_variant_iter_next (notifications_iter, "(&sv)", &notification_id, &serialized))
            {
              g_autoptr (ShellGtkNotification) notification = NULL;

              if (!g_variant_is_of_type (serialized, G_VARIANT_TYPE_VARDICT))
                {
                  g_variant_unref (serialized);
                  continue;
                }

              notification = shell_gtk_notification_new (source, notification_id, serialized);

              /* Stored notifications were seen; no banner again */
              shell_notification_set_acknowledged (SHELL_NOTIFICATION (notification), TRUE);
              shell_notification_source_add_notification (SHELL_NOTIFICATION_SOURCE (source),
                                                          SHELL_NOTIFICATION (notification));
              g_variant_unref (serialized);
            }
          g_variant_iter_free (notifications_iter);
        }
    }

  daemon->loading = FALSE;
}

static void
gtk_method_call (GDBusConnection       *connection,
                 const char            *sender,
                 const char            *object_path,
                 const char            *interface_name,
                 const char            *method_name,
                 GVariant              *parameters,
                 GDBusMethodInvocation *invocation,
                 gpointer               user_data)
{
  GtkDaemon *daemon = user_data;

  if (g_str_equal (method_name, "AddNotification"))
    {
      g_autoptr (GVariant) serialized = NULL;
      g_autoptr (ShellGtkNotification) notification = NULL;
      ShellGtkAppSource *source;
      const char *app_id, *notification_id;
      GVariantDict dict;

      g_variant_get (parameters, "(&s&s@a{sv})", &app_id, &notification_id, &serialized);

      source = gtk_daemon_ensure_app_source (daemon, app_id);
      if (!source)
        {
          g_dbus_method_invocation_return_error (invocation, notification_error_quark (), 0,
                                                 "The app by ID \"%s\" could not be found",
                                                 app_id);
          return;
        }

      g_variant_dict_init (&dict, serialized);
      g_variant_dict_insert (&dict, "timestamp", "x", g_get_real_time () / G_USEC_PER_SEC);

      notification = shell_gtk_notification_new (source, notification_id, g_variant_dict_end (&dict));
      shell_notification_source_add_notification (SHELL_NOTIFICATION_SOURCE (source),
                                                  SHELL_NOTIFICATION (notification));

      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method_name, "RemoveNotification"))
    {
      ShellGtkAppSource *source;
      const char *app_id, *notification_id;

      g_variant_get (parameters, "(&s&s)", &app_id, &notification_id);
      source = g_hash_table_lookup (daemon->sources, app_id);
      if (source)
        shell_gtk_app_source_remove_notification (source, notification_id);

      g_dbus_method_invocation_return_value (invocation, NULL);
    }
}

static const GDBusInterfaceVTable gtk_vtable = { gtk_method_call, NULL, NULL, { 0 } };

static void
gtk_daemon_free (GtkDaemon *daemon)
{
  GHashTableIter iter;
  gpointer source;

  g_hash_table_iter_init (&iter, daemon->sources);
  while (g_hash_table_iter_next (&iter, NULL, &source))
    g_signal_handlers_disconnect_by_data (source, daemon);

  if (daemon->name_id)
    g_bus_unown_name (daemon->name_id);
  if (daemon->registration_id)
    g_dbus_connection_unregister_object (daemon->connection, daemon->registration_id);
  g_clear_object (&daemon->connection);
  g_clear_pointer (&daemon->sources, g_hash_table_unref);
  g_free (daemon);
}

static GtkDaemon *
gtk_daemon_new (GDBusConnection *connection)
{
  g_autoptr (GDBusNodeInfo) info = g_dbus_node_info_new_for_xml (gtk_xml, NULL);
  g_autoptr (GError) error = NULL;
  GtkDaemon *daemon = g_new0 (GtkDaemon, 1);

  daemon->connection = g_object_ref (connection);
  daemon->sources = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  daemon->registration_id =
    g_dbus_connection_register_object (connection, GTK_PATH, info->interfaces[0],
                                       &gtk_vtable, daemon, NULL, &error);
  if (!daemon->registration_id)
    g_warning ("Failed to export the GTK notification server: %s", error->message);

  gtk_daemon_load_notifications (daemon);

  daemon->name_id = g_bus_own_name_on_connection (connection, GTK_NAME,
                                                  G_BUS_NAME_OWNER_FLAGS_REPLACE,
                                                  NULL, NULL, NULL, NULL);
  return daemon;
}

/* ShellNotificationDaemon */

struct _ShellNotificationDaemon
{
  GObject parent_instance;

  FdoDaemon *fdo;
  GtkDaemon *gtk;
};

G_DEFINE_FINAL_TYPE (ShellNotificationDaemon, shell_notification_daemon, G_TYPE_OBJECT)

static void
shell_notification_daemon_finalize (GObject *object)
{
  ShellNotificationDaemon *self = SHELL_NOTIFICATION_DAEMON (object);

  g_clear_pointer (&self->fdo, fdo_daemon_free);
  g_clear_pointer (&self->gtk, gtk_daemon_free);

  G_OBJECT_CLASS (shell_notification_daemon_parent_class)->finalize (object);
}

static void
shell_notification_daemon_class_init (ShellNotificationDaemonClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_notification_daemon_finalize;
}

static void
shell_notification_daemon_init (ShellNotificationDaemon *self)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) connection = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);

  if (!connection)
    {
      g_warning ("No session bus for the notification servers: %s", error->message);
      return;
    }

  self->fdo = fdo_daemon_new (connection);
  self->gtk = gtk_daemon_new (connection);
}

/**
 * shell_notification_daemon_new:
 *
 * Starts the notification servers.
 *
 * Returns: (transfer full): the notification servers
 */
ShellNotificationDaemon *
shell_notification_daemon_new (void)
{
  return g_object_new (SHELL_TYPE_NOTIFICATION_DAEMON, NULL);
}
