/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Network: the top bar icon for the main connection, notifications when
 * activating a connection fails, the captive portal sign-in, the secret
 * agent's component and the helpers the items (shell-network-items.c) and
 * Quick Settings toggles (shell-network-toggles.c) share. Replaces
 * js/ui/status/network.js.
 */

#include "config.h"

#include <atk/atk.h>
#include <glib/gi18n-lib.h>
#include <NetworkManager.h>
#include <polkit/polkit.h>

#include "shell-app-system.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-modem-private.h"
#include "shell-network.h"
#include "shell-network-dialogs.h"
#include "shell-notification.h"
#include "shell-session-mode.h"
#include "shell-spinner.h"
#include "shell-switch.h"
#include "shell-network-private.h"

#define PORTAL_HELPER_NAME "io.github.bagel55.Nitronic.Shell.PortalHelper"
#define PORTAL_HELPER_PATH "/io/github/bagel55/Nitronic/Shell/PortalHelper"

typedef enum
{
  PORTAL_HELPER_RESULT_CANCELLED,
  PORTAL_HELPER_RESULT_COMPLETED,
  PORTAL_HELPER_RESULT_RECHECK,
} PortalHelperResult;

/* Helpers */

const char *
net_signal_to_icon (guint value)
{
  if (value < 20)
    return "none";
  else if (value < 40)
    return "weak";
  else if (value < 50)
    return "ok";
  else if (value < 80)
    return "good";
  else
    return "excellent";
}

char *
net_ssid_to_label (GBytes *ssid)
{
  char *label = NULL;
  gsize len;
  const guint8 *data;

  if (ssid)
    {
      data = g_bytes_get_data (ssid, &len);
      label = nm_utils_ssid_to_utf8 (data, len);
    }

  if (!label)
    label = g_strdup (_("<unknown>"));

  return label;
}

static void
on_panel_launched (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!shell_app_activate_action_finish (SHELL_APP (source), result, &error))
    g_message ("Network: failed to launch Settings panel: %s", error->message);
}

/* NULL-terminated arguments */
void
net_launch_settings_panel (const char *panel,
                           ...)
{
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (),
                                               "org.gnome.Settings.desktop");
  GVariantBuilder args;
  const char *arg;
  va_list ap;
  GVariant *param;

  if (!app)
    return;

  g_variant_builder_init (&args, G_VARIANT_TYPE ("av"));
  va_start (ap, panel);
  while ((arg = va_arg (ap, const char *)))
    g_variant_builder_add (&args, "v", g_variant_new_string (arg));
  va_end (ap);

  param = g_variant_new_parsed ("[<(%s, %v)>]", panel, g_variant_builder_end (&args));
  shell_app_activate_action (app, "launch-panel", param, 0, -1, NULL, on_panel_launched, NULL);
}

gboolean
net_can_reach_internet (NMClient *client,
                        NMDevice *device)
{
  if (nm_client_get_primary_connection (client) != nm_device_get_active_connection (device))
    return TRUE;

  return nm_client_get_connectivity (client) == NM_CONNECTIVITY_FULL;
}

/* Item sorting
 *
 * A list of items sorted by name (or a custom order), and optionally by
 * how recently they were used. */


static int
sort_by_mru (gpointer a,
             gpointer b)
{
  gint64 diff = net_item_get_timestamp (b) - net_item_get_timestamp (a);

  return diff < 0 ? -1 : diff > 0 ? 1 : 0;
}

void
net_item_sorter_init (NetItemSorter *sorter,
                      NetSortFunc   sort,
                      gboolean      track_mru)
{
  sorter->order = g_ptr_array_new ();
  sorter->mru = track_mru ? g_ptr_array_new () : NULL;
  sorter->sort = sort;
}

void
net_item_sorter_clear (NetItemSorter *sorter)
{
  g_clear_pointer (&sorter->order, g_ptr_array_unref);
  g_clear_pointer (&sorter->mru, g_ptr_array_unref);
}

static guint
lower_bound (GPtrArray *array,
             gpointer   value,
             NetSortFunc   cmp)
{
  guint min, max, mid;

  if (array->len == 0)
    return 0;

  min = 0;
  max = array->len;
  while (min < max - 1)
    {
      mid = (min + max) / 2;
      if (cmp (array->pdata[mid], value) < 0)
        min = mid + 1;
      else
        max = mid;
    }

  return min == max || cmp (array->pdata[min], value) < 0 ? max : min;
}

static guint
upsert_into (GPtrArray *array,
             gpointer   item,
             NetSortFunc   cmp)
{
  guint pos;

  g_ptr_array_remove (array, item);
  pos = lower_bound (array, item, cmp);
  g_ptr_array_insert (array, pos, item);
  return pos;
}

guint
net_item_sorter_upsert (NetItemSorter *sorter,
                        gpointer      item)
{
  if (sorter->mru)
    upsert_into (sorter->mru, item, sort_by_mru);

  return upsert_into (sorter->order, item, sorter->sort);
}

void
net_item_sorter_delete (NetItemSorter *sorter,
                        gpointer      item)
{
  if (sorter->mru)
    g_ptr_array_remove (sorter->mru, item);
  g_ptr_array_remove (sorter->order, item);
}

gpointer
net_item_sorter_first (NetItemSorter *sorter)
{
  return sorter->order->len > 0 ? sorter->order->pdata[0] : NULL;
}

gpointer
net_item_sorter_first_mru (NetItemSorter *sorter)
{
  return sorter->mru->len > 0 ? sorter->mru->pdata[0] : NULL;
}

/* Captive portals */

typedef struct
{
  ShellNetworkIndicator *indicator; /* owner */
  char *check_uri;
  GHashTable *connectivity_queue; /* paths awaiting the portal helper */
  GHashTable *notifications;      /* path → ShellNotification */
  GDBusProxy *portal_helper;
  GCancellable *cancellable;
} PortalHandler;

#ifdef HAVE_PORTAL_HELPER
static void network_indicator_recheck_portal (ShellNetworkIndicator *self,
                                              const char            *path);
#endif

static void
on_portal_notification_destroy (ShellNotification *notification,
                                guint              reason,
                                PortalHandler     *handler)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, handler->notifications);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      if (value == notification)
        {
          g_hash_table_iter_remove (&iter);
          break;
        }
    }
}

static void
portal_handler_close (PortalHandler *handler,
                      const char    *path)
{
  if (handler->portal_helper)
    g_dbus_proxy_call (handler->portal_helper, "Close", g_variant_new ("(o)", path),
                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

#ifdef HAVE_PORTAL_HELPER
static void
portal_handler_remove_connection (PortalHandler *handler,
                                  const char    *path)
{
  ShellNotification *notification;

  if (g_hash_table_remove (handler->connectivity_queue, path))
    portal_handler_close (handler, path);

  notification = g_hash_table_lookup (handler->notifications, path);
  if (notification)
    {
      g_object_ref (notification);
      g_signal_handlers_disconnect_by_data (notification, handler);
      g_hash_table_remove (handler->notifications, path);
      shell_notification_destroy (notification, SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
      g_object_unref (notification);
    }
}
#endif

#ifdef HAVE_PORTAL_HELPER
static void
on_portal_helper_signal (GDBusProxy    *proxy,
                         const char    *sender_name,
                         const char    *signal_name,
                         GVariant      *parameters,
                         PortalHandler *handler)
{
  const char *path;
  guint result;

  if (!g_str_equal (signal_name, "StatusChanged") ||
      !g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(ou)")))
    return;

  g_variant_get (parameters, "(&ou)", &path, &result);

  if (result == PORTAL_HELPER_RESULT_CANCELLED)
    {
      /* Keep the connection queued so the user isn't asked to log in
       * again until the queue is flushed: once they pick a better
       * connection or get full connectivity some other way */
    }
  else if (result == PORTAL_HELPER_RESULT_COMPLETED)
    {
      portal_handler_remove_connection (handler, path);
    }
  else if (result == PORTAL_HELPER_RESULT_RECHECK)
    {
      network_indicator_recheck_portal (handler->indicator, path);
    }
  else
    {
      g_message ("Network: invalid result from portal helper: %u", result);
    }
}

typedef struct
{
  PortalHandler *handler;
  char *path;
  guint32 timestamp;
} AuthenticateData;

static void
portal_handler_authenticate (PortalHandler *handler,
                             const char    *path,
                             guint32        timestamp)
{
  if (handler->portal_helper)
    g_dbus_proxy_call (handler->portal_helper, "Authenticate",
                       g_variant_new ("(osu)", path, handler->check_uri ? handler->check_uri : "",
                                      timestamp),
                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  g_hash_table_add (handler->connectivity_queue, g_strdup (path));
}

static void
on_portal_helper_proxy (GObject      *source,
                        GAsyncResult *result,
                        gpointer      user_data)
{
  AuthenticateData *data = user_data;
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);

  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      if (!proxy)
        g_warning ("Network: error launching the portal helper: %s", error->message);

      if (proxy && !data->handler->portal_helper)
        {
          data->handler->portal_helper = proxy;
          g_signal_connect (proxy, "g-signal", G_CALLBACK (on_portal_helper_signal), data->handler);
        }
      else if (proxy)
        {
          g_object_unref (proxy);
        }

      portal_handler_authenticate (data->handler, data->path, data->timestamp);
    }

  g_free (data->path);
  g_free (data);
}
#endif

static void
on_portal_notification_activated (ShellNotification *notification,
                                  PortalHandler     *handler)
{
  ShellGlobal *global = shell_global_get ();
  g_autoptr (GAppLaunchContext) context =
    G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (global,
                                                                  shell_global_get_current_time (global),
                                                                  -1));
#ifdef HAVE_PORTAL_HELPER
  {
    const char *path = g_object_get_data (G_OBJECT (notification), "shell-portal-path");
    guint32 timestamp = shell_global_get_current_time (global);

    if (handler->portal_helper)
      {
        portal_handler_authenticate (handler, path, timestamp);
      }
    else
      {
        AuthenticateData *data = g_new0 (AuthenticateData, 1);

        data->handler = handler;
        data->path = g_strdup (path);
        data->timestamp = timestamp;
        g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                                  PORTAL_HELPER_NAME, PORTAL_HELPER_PATH, PORTAL_HELPER_NAME,
                                  handler->cancellable, on_portal_helper_proxy, data);
      }
  }
#else
  if (handler->check_uri)
    g_app_info_launch_default_for_uri (handler->check_uri, context, NULL);
#endif

  shell_global_launching_from_menu (global);
}

static void
portal_handler_add_connection (PortalHandler *handler,
                               const char    *name,
                               const char    *path)
{
  ShellNotificationSource *source;
  ShellNotification *notification;

  if (g_hash_table_contains (handler->connectivity_queue, path) ||
      g_hash_table_contains (handler->notifications, path))
    return;

  source = shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "title", _("Sign in to Network"),
                               "body", name,
                               NULL);
  g_object_set_data_full (G_OBJECT (notification), "shell-portal-path", g_strdup (path), g_free);
  g_signal_connect (notification, "activated",
                    G_CALLBACK (on_portal_notification_activated), handler);
  g_signal_connect (notification, "destroy",
                    G_CALLBACK (on_portal_notification_destroy), handler);
  g_hash_table_insert (handler->notifications, g_strdup (path), notification);
  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);   /* the source holds it; the table drops it on destroy */
}

static void
portal_handler_clear (PortalHandler *handler)
{
  GHashTableIter iter;
  gpointer key, value;
  g_autoptr (GPtrArray) notifications = g_ptr_array_new_with_free_func (g_object_unref);
  guint i;

  g_hash_table_iter_init (&iter, handler->connectivity_queue);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    portal_handler_close (handler, key);
  g_hash_table_remove_all (handler->connectivity_queue);

  g_hash_table_iter_init (&iter, handler->notifications);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      g_signal_handlers_disconnect_by_data (value, handler);
      g_ptr_array_add (notifications, g_object_ref (value));
    }
  g_hash_table_remove_all (handler->notifications);

  for (i = 0; i < notifications->len; i++)
    shell_notification_destroy (notifications->pdata[i],
                                SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
}

static PortalHandler *
portal_handler_new (ShellNetworkIndicator *indicator,
                    const char            *check_uri)
{
  PortalHandler *handler = g_new0 (PortalHandler, 1);

  handler->indicator = indicator;
  handler->check_uri = g_strdup (check_uri);
  handler->connectivity_queue = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  handler->notifications = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  handler->cancellable = g_cancellable_new ();
  return handler;
}

static void
portal_handler_free (PortalHandler *handler)
{
  GHashTableIter iter;
  gpointer value;

  g_cancellable_cancel (handler->cancellable);
  g_clear_object (&handler->cancellable);

  g_hash_table_iter_init (&iter, handler->notifications);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    g_signal_handlers_disconnect_by_data (value, handler);

  if (handler->portal_helper)
    g_signal_handlers_disconnect_by_data (handler->portal_helper, handler);
  g_clear_object (&handler->portal_helper);
  g_clear_pointer (&handler->connectivity_queue, g_hash_table_unref);
  g_clear_pointer (&handler->notifications, g_hash_table_unref);
  g_free (handler->check_uri);
  g_free (handler);
}

/* ShellNetworkIndicator */

struct _ShellNetworkIndicator
{
  ShellSystemIndicator parent_instance;

  GCancellable *cancellable;
  NMClient *client;
  PortalHandler *portal_handler;
  NMActiveConnection *main_connection;
  ShellNotification *notification;
  GPermission *config_permission;

  ShellNetToggle *wired_toggle;
  ShellNetToggle *wireless_toggle;
  ShellNetToggle *modem_toggle;
  ShellNetToggle *bt_toggle;
  ShellNetToggle *vpn_toggle;

  StIcon *primary_indicator;
  StIcon *vpn_indicator;
  GBindingGroup *primary_indicator_binding;
  GBinding *nm_running_binding;
};

G_DEFINE_FINAL_TYPE (ShellNetworkIndicator, shell_network_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static ShellNetToggle *
toggle_for_device_type (ShellNetworkIndicator *self,
                        NMDeviceType           type)
{
  switch (type)
    {
    case NM_DEVICE_TYPE_ETHERNET:
      return self->wired_toggle;
    case NM_DEVICE_TYPE_WIFI:
      return self->wireless_toggle;
    case NM_DEVICE_TYPE_MODEM:
      return self->modem_toggle;
    case NM_DEVICE_TYPE_BT:
      return self->bt_toggle;
    default:
      return NULL;
    }
}

static void
on_notification_destroy (ShellNotification     *notification,
                         guint                  reason,
                         ShellNetworkIndicator *self)
{
  if (self->notification == notification)
    g_clear_object (&self->notification);
}

static void
dismiss_notification (ShellNetworkIndicator *self)
{
  g_autoptr (ShellNotification) notification = g_steal_pointer (&self->notification);

  if (notification)
    shell_notification_destroy (notification, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
}

static void
on_activation_failed (ShellNetworkIndicator *self)
{
  ShellNotificationSource *source;

  dismiss_notification (self);

  source = shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  self->notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                                     "source", source,
                                     "title", _("Connection failed"),
                                     "body", _("Activation of network connection failed"),
                                     "icon-name", "network-error-symbolic",
                                     "urgency", SHELL_NOTIFICATION_URGENCY_HIGH,
                                     "is-transient", TRUE,
                                     NULL);
  g_signal_connect_object (self->notification, "destroy",
                           G_CALLBACK (on_notification_destroy), self, 0);
  shell_notification_source_add_notification (source, self->notification);
}

static void
update_icon (ShellNetworkIndicator *self)
{
  const GPtrArray *devices = self->main_connection
    ? nm_active_connection_get_devices (self->main_connection) : NULL;
  NMDevice *device = devices && devices->len > 0 ? devices->pdata[0] : NULL;
  ShellNetToggle *primary_toggle = device ? toggle_for_device_type (self, nm_device_get_device_type (device)) : NULL;

  g_binding_group_set_source (self->primary_indicator_binding, primary_toggle);

  if (!primary_toggle)
    {
      if (nm_client_get_connectivity (self->client) == NM_CONNECTIVITY_FULL)
        st_icon_set_icon_name (self->primary_indicator, "network-wired-symbolic");
      else
        st_icon_set_icon_name (self->primary_indicator, "network-wired-no-route-symbolic");
    }

  shell_actor_set_visible (CLUTTER_ACTOR (self->primary_indicator),
                             primary_toggle != NULL ||
                             nm_client_get_state (self->client) == NM_STATE_CONNECTED_GLOBAL);
}

static void
sync_connectivity (ShellNetworkIndicator *self)
{
  NMConnectivityState connectivity;
  gboolean is_portal;

  update_icon (self);

  if (!self->main_connection ||
      nm_active_connection_get_state (self->main_connection) != NM_ACTIVE_CONNECTION_STATE_ACTIVATED)
    {
      portal_handler_clear (self->portal_handler);
      return;
    }

  if (shell_session_mode_get_is_greeter (shell_session_mode_get_default ()))
    return;

  connectivity = nm_client_get_connectivity (self->client);
  is_portal = connectivity == NM_CONNECTIVITY_PORTAL;

  /* For testing, any value below FULL may count as a portal: LIMITED is
   * easy to get with a tethered phone, and NONE with a connection set up
   * without a default route */
  if (g_getenv ("NITRONIC_SHELL_CONNECTIVITY_TEST"))
    is_portal = is_portal || connectivity < NM_CONNECTIVITY_FULL;

  if (is_portal)
    portal_handler_add_connection (self->portal_handler,
                                   nm_active_connection_get_id (self->main_connection),
                                   nm_object_get_path (NM_OBJECT (self->main_connection)));
  else
    portal_handler_clear (self->portal_handler);
}

static void
main_connection_state_changed (ShellNetworkIndicator *self)
{
  if (nm_active_connection_get_state (self->main_connection) == NM_ACTIVE_CONNECTION_STATE_ACTIVATED)
    dismiss_notification (self);
}

static void
sync_main_connection (ShellNetworkIndicator *self)
{
  NMActiveConnection *main_connection;

  if (self->main_connection)
    g_signal_handlers_disconnect_by_data (self->main_connection, self);

  main_connection = nm_client_get_primary_connection (self->client);
  if (!main_connection)
    main_connection = nm_client_get_activating_connection (self->client);
  g_set_object (&self->main_connection, main_connection);

  if (self->main_connection)
    {
      g_signal_connect_swapped (self->main_connection, "notify::state",
                                G_CALLBACK (main_connection_state_changed), self);
      main_connection_state_changed (self);
    }

  sync_connectivity (self);
}

#ifdef HAVE_PORTAL_HELPER
static void
on_connectivity_checked (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  g_autofree char *path = user_data;
  g_autoptr (GError) error = NULL;
  NMConnectivityState state;
  ShellNetworkIndicator *self;

  state = nm_client_check_connectivity_finish (NM_CLIENT (source), result, &error);
  if (error)
    return;

  self = g_object_get_data (source, "shell-network-indicator");
  if (self && state >= NM_CONNECTIVITY_FULL)
    portal_handler_remove_connection (self->portal_handler, path);
}

static void
network_indicator_recheck_portal (ShellNetworkIndicator *self,
                                  const char            *path)
{
  nm_client_check_connectivity_async (self->client, self->cancellable,
                                      on_connectivity_checked, g_strdup (path));
}

#endif

static void
on_permission (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GPermission *permission = polkit_permission_new_finish (result, &error);
  ShellNetworkIndicator *self;
  GList *items, *l;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_NETWORK_INDICATOR (user_data);
  if (!permission)
    {
      g_message ("Network: no permission to control network connections: %s", error->message);
      return;
    }

  self->config_permission = permission;

  items = shell_system_indicator_get_quick_settings_items (SHELL_SYSTEM_INDICATOR (self));
  for (l = items; l; l = l->next)
    g_object_bind_property (permission, "allowed", l->data, "reactive", G_BINDING_SYNC_CREATE);
  g_list_free (items);
}

static void
on_client (GObject      *source,
           GAsyncResult *result,
           gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  NMClient *client = nm_client_new_finish (result, &error);
  ShellNetworkIndicator *self;
  ShellNetToggle *toggles[5];
  guint i;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_NETWORK_INDICATOR (user_data);
  if (!client)
    {
      g_warning ("Network: failed to talk to NetworkManager: %s", error->message);
      return;
    }

  self->client = client;
  g_object_set_data (G_OBJECT (client), "shell-network-indicator", self);

  toggles[0] = self->wired_toggle;
  toggles[1] = self->wireless_toggle;
  toggles[2] = self->modem_toggle;
  toggles[3] = self->bt_toggle;
  toggles[4] = self->vpn_toggle;
  for (i = 0; i < G_N_ELEMENTS (toggles); i++)
    net_toggle_set_client (toggles[i], client);

  self->nm_running_binding = g_object_bind_property (client, "nm-running", self, "visible",
                                                    G_BINDING_SYNC_CREATE);

  self->portal_handler = portal_handler_new (self, nm_client_connectivity_check_get_uri (client));

  g_signal_connect_object (client, "notify::primary-connection",
                           G_CALLBACK (sync_main_connection), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (client, "notify::activating-connection",
                           G_CALLBACK (sync_main_connection), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (client, "notify::connectivity",
                           G_CALLBACK (sync_connectivity), self, G_CONNECT_SWAPPED);
  sync_main_connection (self);

  polkit_permission_new ("org.freedesktop.NetworkManager.network-control", NULL,
                         self->cancellable, on_permission, self);
}

static void
shell_network_indicator_dispose (GObject *object)
{
  ShellNetworkIndicator *self = SHELL_NETWORK_INDICATOR (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);

  /* The client's last unref suppresses its own queued notifies, but
   * notify::nm-running still gets through: nothing of this indicator may
   * answer it once dispose has started */
  if (self->client)
    g_signal_handlers_disconnect_by_data (self->client, self);
  g_clear_pointer (&self->nm_running_binding, g_binding_unbind);

  if (self->primary_indicator_binding)
    g_binding_group_set_source (self->primary_indicator_binding, NULL);
  g_clear_object (&self->primary_indicator_binding);

  if (self->main_connection)
    g_signal_handlers_disconnect_by_data (self->main_connection, self);
  g_clear_object (&self->main_connection);
  g_clear_pointer (&self->portal_handler, portal_handler_free);
  g_clear_object (&self->notification);
  g_clear_object (&self->config_permission);

  if (self->client)
    g_object_set_data (G_OBJECT (self->client), "shell-network-indicator", NULL);
  g_clear_object (&self->client);

  G_OBJECT_CLASS (shell_network_indicator_parent_class)->dispose (object);
}

static void
shell_network_indicator_class_init (ShellNetworkIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_network_indicator_dispose;
}

static void
shell_network_indicator_init (ShellNetworkIndicator *self)
{
  ShellSystemIndicator *indicator = SHELL_SYSTEM_INDICATOR (self);
  ShellNetToggle *toggles[5];
  guint i;

  self->cancellable = g_cancellable_new ();

  self->wired_toggle = g_object_new (NET_TYPE_WIRED_TOGGLE, NULL);
  self->wireless_toggle = g_object_new (NET_TYPE_WIRELESS_TOGGLE, NULL);
  self->modem_toggle = g_object_new (NET_TYPE_MODEM_TOGGLE, NULL);
  self->bt_toggle = g_object_new (NET_TYPE_BT_TOGGLE, NULL);
  self->vpn_toggle = g_object_new (NET_TYPE_VPN_TOGGLE, NULL);

  toggles[0] = self->wired_toggle;
  toggles[1] = self->wireless_toggle;
  toggles[2] = self->modem_toggle;
  toggles[3] = self->bt_toggle;
  toggles[4] = self->vpn_toggle;
  for (i = 0; i < G_N_ELEMENTS (toggles); i++)
    {
      shell_system_indicator_add_quick_settings_item (indicator, CLUTTER_ACTOR (toggles[i]));
      g_signal_connect_object (toggles[i], "activation-failed",
                               G_CALLBACK (on_activation_failed), self, G_CONNECT_SWAPPED);
    }

  self->primary_indicator = shell_system_indicator_add_indicator (indicator);
  self->vpn_indicator = shell_system_indicator_add_indicator (indicator);

  self->primary_indicator_binding = g_binding_group_new ();
  g_binding_group_bind (self->primary_indicator_binding, "icon-name",
                        self->primary_indicator, "icon-name", G_BINDING_DEFAULT);

  g_object_bind_property (self->vpn_toggle, "checked", self->vpn_indicator, "visible",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->vpn_toggle, "icon-name", self->vpn_indicator, "icon-name",
                          G_BINDING_SYNC_CREATE);

  nm_client_new_async (self->cancellable, on_client, self);
}

ShellNetworkIndicator *
shell_network_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_NETWORK_INDICATOR, NULL);
}

/* ShellNetworkAgentComponent: registers the secret agent, shows the
 * secrets dialog or VPN helper for each request, and turns requests
 * NetworkManager made on its own into notifications first */

struct _ShellNetworkAgentComponent
{
  GObject parent_instance;

  ShellNetworkAgent *native;
  GCancellable *cancellable;

  GHashTable *dialogs;       /* request id → ShellNetworkSecretDialog */
  GHashTable *vpn_requests;  /* request id → ShellVpnRequest */
  GHashTable *notifications; /* request id → ShellNotification */
};

G_DEFINE_FINAL_TYPE (ShellNetworkAgentComponent, shell_network_agent_component, G_TYPE_OBJECT)

typedef struct
{
  ShellNetworkAgentComponent *self;
  char *request_id;
  NMConnection *connection;
  char *setting_name;
  GStrv hints;
  int flags;
  gboolean answered;
} AgentRequest;

static void
agent_request_free (gpointer data,
                    GClosure *closure)
{
  AgentRequest *request = data;

  g_free (request->request_id);
  g_clear_object (&request->connection);
  g_free (request->setting_name);
  g_strfreev (request->hints);
  g_free (request);
}

static void
on_vpn_request_done (ShellVpnRequest            *vpn_request,
                     ShellNetworkAgentComponent *self)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, self->vpn_requests);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      if (value == vpn_request)
        {
          g_hash_table_iter_remove (&iter);
          break;
        }
    }
}

static void
on_secret_dialog_destroy (ShellNetworkSecretDialog   *dialog,
                          ShellNetworkAgentComponent *self)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, self->dialogs);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      if (value == dialog)
        {
          g_hash_table_iter_remove (&iter);
          break;
        }
    }
}

static void
agent_handle_request (ShellNetworkAgentComponent *self,
                      const char                 *request_id,
                      NMConnection               *connection,
                      const char                 *setting_name,
                      const char * const         *hints,
                      int                         flags)
{
  if (g_strcmp0 (setting_name, "vpn") == 0)
    {
      ShellVpnRequest *vpn_request = shell_vpn_request_new (self->native, request_id, connection,
                                                            hints, flags);

      g_signal_connect_object (vpn_request, "done", G_CALLBACK (on_vpn_request_done), self, 0);
      g_hash_table_insert (self->vpn_requests, g_strdup (request_id), vpn_request);
      return;
    }

  {
    ShellNetworkSecretDialog *dialog = shell_network_secret_dialog_new (self->native, request_id,
                                                                        connection, setting_name,
                                                                        hints, flags);

    g_object_ref_sink (dialog);
    g_signal_connect_object (dialog, "destroy", G_CALLBACK (on_secret_dialog_destroy), self, 0);
    g_hash_table_insert (self->dialogs, g_strdup (request_id), dialog);
    shell_modal_dialog_open (SHELL_MODAL_DIALOG (dialog));
  }
}

static void
on_agent_notification_activated (ShellNotification *notification,
                                 AgentRequest      *request)
{
  request->answered = TRUE;
  agent_handle_request (request->self, request->request_id, request->connection,
                        request->setting_name, (const char * const *) request->hints,
                        request->flags);
}

static void
on_agent_notification_destroy (ShellNotification *notification,
                               guint              reason,
                               AgentRequest      *request)
{
  ShellNetworkAgentComponent *self = request->self;

  if (!request->answered && self->native)
    shell_network_agent_respond (self->native, request->request_id,
                                 SHELL_NETWORK_AGENT_USER_CANCELED);

  if (g_hash_table_lookup (self->notifications, request->request_id) == notification)
    g_hash_table_remove (self->notifications, request->request_id);
}

static void
agent_show_notification (ShellNetworkAgentComponent *self,
                         const char                 *request_id,
                         NMConnection               *connection,
                         const char                 *setting_name,
                         const char * const         *hints,
                         int                         flags)
{
  NMSettingConnection *connection_setting = nm_connection_get_setting_connection (connection);
  const char *connection_type = nm_setting_connection_get_connection_type (connection_setting);
  g_autofree char *body = NULL;
  const char *title;
  ShellNotificationSource *source;
  ShellNotification *notification;
  AgentRequest *request;

  if (g_strcmp0 (connection_type, NM_SETTING_WIRELESS_SETTING_NAME) == 0)
    {
      NMSettingWireless *wireless = nm_connection_get_setting_wireless (connection);
      g_autofree char *ssid = net_ssid_to_label (wireless ? nm_setting_wireless_get_ssid (wireless) : NULL);

      title = _("Authentication required");
      body = g_strdup_printf (_("Passwords or encryption keys are required to access the wireless network “%s”"),
                              ssid);
    }
  else if (g_strcmp0 (connection_type, NM_SETTING_WIRED_SETTING_NAME) == 0)
    {
      title = _("Wired 802.1X authentication");
      body = g_strdup_printf (_("A password is required to connect to “%s”"),
                              nm_connection_get_id (connection));
    }
  else if (g_strcmp0 (connection_type, NM_SETTING_PPPOE_SETTING_NAME) == 0)
    {
      title = _("DSL authentication");
      body = g_strdup_printf (_("A password is required to connect to “%s”"),
                              nm_connection_get_id (connection));
    }
  else if (g_strcmp0 (connection_type, NM_SETTING_GSM_SETTING_NAME) == 0 &&
           hints && g_strv_contains (hints, "pin"))
    {
      title = _("PIN code required");
      body = g_strdup (_("PIN code is needed for the mobile broadband device"));
    }
  else if (g_strcmp0 (connection_type, NM_SETTING_GSM_SETTING_NAME) == 0 ||
           g_strcmp0 (connection_type, NM_SETTING_CDMA_SETTING_NAME) == 0 ||
           g_strcmp0 (connection_type, NM_SETTING_BLUETOOTH_SETTING_NAME) == 0)
    {
      title = _("Authentication required");
      body = g_strdup_printf (_("A password is required to connect to “%s”"),
                              nm_setting_connection_get_id (connection_setting));
    }
  else if (g_strcmp0 (connection_type, NM_SETTING_VPN_SETTING_NAME) == 0)
    {
      title = _("VPN password");
      body = g_strdup_printf (_("A password is required to connect to “%s”"),
                              nm_setting_connection_get_id (connection_setting));
    }
  else
    {
      g_message ("Network: invalid connection type: %s", connection_type);
      shell_network_agent_respond (self->native, (char *) request_id, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
      return;
    }

  source = shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "title", title,
                               "body", body,
                               "icon-name", "dialog-password-symbolic",
                               NULL);

  request = g_new0 (AgentRequest, 1);
  request->self = self;
  request->request_id = g_strdup (request_id);
  request->connection = g_object_ref (connection);
  request->setting_name = g_strdup (setting_name);
  request->hints = g_strdupv ((GStrv) hints);
  request->flags = flags;

  g_signal_connect (notification, "activated", G_CALLBACK (on_agent_notification_activated), request);
  g_signal_connect_data (notification, "destroy", G_CALLBACK (on_agent_notification_destroy), request,
                         agent_request_free, 0);

  g_hash_table_insert (self->notifications, g_strdup (request_id), notification);
  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);   /* the source holds it; the table drops it on destroy */
}

static void
on_new_request (ShellNetworkAgent          *agent,
                const char                 *request_id,
                NMConnection               *connection,
                const char                 *setting_name,
                GStrv                       hints,
                int                         flags,
                ShellNetworkAgentComponent *self)
{
  if (!(flags & NM_SECRET_AGENT_GET_SECRETS_FLAG_USER_REQUESTED))
    agent_show_notification (self, request_id, connection, setting_name,
                             (const char * const *) hints, flags);
  else
    agent_handle_request (self, request_id, connection, setting_name,
                          (const char * const *) hints, flags);
}

static void
on_cancel_request (ShellNetworkAgent          *agent,
                   const char                 *request_id,
                   ShellNetworkAgentComponent *self)
{
  ShellNetworkSecretDialog *dialog = g_hash_table_lookup (self->dialogs, request_id);
  ShellVpnRequest *vpn_request;

  if (dialog)
    {
      g_object_ref (dialog);
      g_hash_table_remove (self->dialogs, request_id);
      shell_modal_dialog_close (SHELL_MODAL_DIALOG (dialog));
      clutter_actor_destroy (CLUTTER_ACTOR (dialog));
      g_object_unref (dialog);
    }
  else if ((vpn_request = g_hash_table_lookup (self->vpn_requests, request_id)))
    {
      g_object_ref (vpn_request);
      g_hash_table_remove (self->vpn_requests, request_id);
      shell_vpn_request_cancel (vpn_request, FALSE);
      g_object_unref (vpn_request);
    }
}

static void
on_agent_initialized (GObject      *source,
                      GAsyncResult *result,
                      gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  ShellNetworkAgentComponent *self;

  if (g_async_initable_init_finish (G_ASYNC_INITABLE (source), result, &error) ||
      g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_NETWORK_AGENT_COMPONENT (user_data);
  g_warning ("Network: error initializing the NetworkManager Agent: %s", error->message);
  g_signal_handlers_disconnect_by_data (self->native, self);
  g_clear_object (&self->native);
}

/**
 * shell_network_agent_component_enable:
 * @self: a #ShellNetworkAgentComponent
 *
 * Registers the secret agent.
 */
void
shell_network_agent_component_enable (ShellNetworkAgentComponent *self)
{
  if (!self->native)
    return;

  /* Registers once initialized, and again whenever NetworkManager restarts */
  nm_secret_agent_old_enable (NM_SECRET_AGENT_OLD (self->native), TRUE);
}

/**
 * shell_network_agent_component_disable:
 * @self: a #ShellNetworkAgentComponent
 *
 * Cancels requests in progress and unregisters the secret agent.
 */
void
shell_network_agent_component_disable (ShellNetworkAgentComponent *self)
{
  g_autoptr (GList) dialogs = g_hash_table_get_values (self->dialogs);
  g_autoptr (GList) vpn_requests = g_hash_table_get_values (self->vpn_requests);
  g_autoptr (GList) notifications = g_hash_table_get_values (self->notifications);
  GList *l;

  for (l = dialogs; l; l = l->next)
    g_object_ref (l->data);
  for (l = vpn_requests; l; l = l->next)
    g_object_ref (l->data);
  for (l = notifications; l; l = l->next)
    g_object_ref (l->data);

  for (l = dialogs; l; l = l->next)
    {
      shell_network_secret_dialog_cancel (l->data);
      g_object_unref (l->data);
    }
  g_hash_table_remove_all (self->dialogs);

  for (l = vpn_requests; l; l = l->next)
    {
      shell_vpn_request_cancel (l->data, TRUE);
      g_object_unref (l->data);
    }
  g_hash_table_remove_all (self->vpn_requests);

  for (l = notifications; l; l = l->next)
    {
      shell_notification_destroy (l->data, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
      g_object_unref (l->data);
    }
  g_hash_table_remove_all (self->notifications);

  if (!self->native)
    return;

  nm_secret_agent_old_enable (NM_SECRET_AGENT_OLD (self->native), FALSE);
}

static void
shell_network_agent_component_dispose (GObject *object)
{
  ShellNetworkAgentComponent *self = SHELL_NETWORK_AGENT_COMPONENT (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->native)
    g_signal_handlers_disconnect_by_data (self->native, self);
  g_clear_object (&self->native);
  g_clear_pointer (&self->dialogs, g_hash_table_unref);
  g_clear_pointer (&self->vpn_requests, g_hash_table_unref);
  g_clear_pointer (&self->notifications, g_hash_table_unref);

  G_OBJECT_CLASS (shell_network_agent_component_parent_class)->dispose (object);
}

static void
shell_network_agent_component_class_init (ShellNetworkAgentComponentClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_network_agent_component_dispose;
}

static void
shell_network_agent_component_init (ShellNetworkAgentComponent *self)
{
  self->cancellable = g_cancellable_new ();
  self->dialogs = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  self->vpn_requests = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  self->notifications = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  self->native = g_object_new (SHELL_TYPE_NETWORK_AGENT,
                               "identifier", "io.github.bagel55.Nitronic.Shell.NetworkAgent",
                               "capabilities", NM_SECRET_AGENT_CAPABILITY_VPN_HINTS,
                               "auto-register", FALSE,
                               "force-always-ask",
                               shell_session_mode_get_is_greeter (shell_session_mode_get_default ()),
                               NULL);

  g_signal_connect (self->native, "new-request", G_CALLBACK (on_new_request), self);
  g_signal_connect (self->native, "cancel-request", G_CALLBACK (on_cancel_request), self);

  g_async_initable_init_async (G_ASYNC_INITABLE (self->native), G_PRIORITY_DEFAULT,
                               self->cancellable, on_agent_initialized, self);
}

/**
 * shell_network_agent_component_new:
 *
 * Returns: (transfer full): the network agent component
 */
ShellNetworkAgentComponent *
shell_network_agent_component_new (void)
{
  return g_object_new (SHELL_TYPE_NETWORK_AGENT_COMPONENT, NULL);
}
