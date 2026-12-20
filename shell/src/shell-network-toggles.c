/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The network Quick Settings toggles: VPN, Wi-Fi (with its scans),
 * wired, Bluetooth tethering and mobile broadband, each listing its
 * items. Part of js/ui/status/network.js's replacement, with
 * shell-network.c and shell-network-items.c.
 */

#include "config.h"

#include "shell-network-private.h"

/* NetToggle: a Quick Settings toggle listing items */

typedef struct
{
  NMClient *client;
  GHashTable *items; /* NMConnection or NMDevice → NetMenuItem */
  NetItemSorter sorter;
  ShellPopupMenuSection *items_section;
  GBindingGroup *item_binding;
} ShellNetTogglePrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNetToggle, net_toggle, SHELL_TYPE_QUICK_MENU_TOGGLE)

static void net_toggle_real_setup (ShellNetToggle *self);
static void net_toggle_constructed (GObject *object);

enum
{
  TOGGLE_ACTIVATION_FAILED,
  TOGGLE_N_SIGNALS
};

static guint toggle_signals[TOGGLE_N_SIGNALS];

static ShellPopupMenuBase *
net_toggle_get_menu (ShellNetToggle *self)
{
  return shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (self));
}

static NMClient *
net_toggle_get_client (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);

  return priv->client;
}

static ShellNetMenuItem *
net_toggle_get_primary_item_binding_source (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  g_autoptr (GObject) source = g_binding_group_dup_source (priv->item_binding);

  /* The item stays alive while it is in the menu */
  return (ShellNetMenuItem *) source;
}

static void
net_toggle_sync (ShellNetToggle *self)
{
  NET_TOGGLE_GET_CLASS (self)->sync (self);
}

static GPtrArray *
net_toggle_get_active_items (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  GPtrArray *active = g_ptr_array_new ();
  guint i;

  for (i = 0; i < priv->sorter.order->len; i++)
    {
      if (net_menu_item_get_is_active (priv->sorter.order->pdata[i]))
        g_ptr_array_add (active, priv->sorter.order->pdata[i]);
    }

  return active;
}

static void
net_toggle_real_activate_toggle (ShellNetToggle *self)
{
  g_autoptr (GPtrArray) active = net_toggle_get_active_items (self);
  ShellNetMenuItem *primary;
  guint i;

  if (active->len > 0)
    {
      for (i = 0; i < active->len; i++)
        shell_popup_base_menu_item_activate (active->pdata[i], NULL);
      return;
    }

  primary = net_toggle_get_primary_item_binding_source (self);
  if (primary)
    shell_popup_base_menu_item_activate (SHELL_POPUP_BASE_MENU_ITEM (primary), NULL);
}

/* Ignore the item's label with several active items, and say how many
 * are connected instead */
static char *
net_toggle_real_transform_subtitle (ShellNetToggle *self,
                                    const char     *source)
{
  guint n_active = 0;
  gboolean checked = FALSE;

  g_object_get (self, "checked", &checked, NULL);
  if (checked)
    {
      g_autoptr (GPtrArray) active = net_toggle_get_active_items (self);

      n_active = active->len;
    }

  if (n_active > 1)
    return g_strdup_printf (ngettext ("%d connected", "%d connected", n_active), n_active);

  return g_strdup (source);
}

static void
net_toggle_update_items_visibility (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  guint i;

  for (i = 0; i < priv->sorter.mru->len; i++)
    shell_actor_set_visible (priv->sorter.mru->pdata[i], i < MAX_VISIBLE_NETWORKS);
}

static void
net_toggle_real_update_checked (ShellNetToggle *self)
{
  g_autoptr (GPtrArray) active = net_toggle_get_active_items (self);

  g_object_set (self, "checked", active->len > 0, NULL);
}

static ShellNetMenuItem *
net_toggle_real_get_primary_item (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  g_autoptr (GPtrArray) active = net_toggle_get_active_items (self);
  ShellNetMenuItem *last_used;
  guint i;

  /* active items first */
  if (active->len > 0)
    return active->pdata[0];

  /* then the most recently used */
  last_used = net_item_sorter_first_mru (&priv->sorter);
  if (last_used && net_item_get_timestamp (last_used) > 0)
    return last_used;

  /* else the top-most visible item */
  for (i = 0; i < priv->sorter.order->len; i++)
    {
      if (clutter_actor_is_visible (priv->sorter.order->pdata[i]))
        return priv->sorter.order->pdata[i];
    }

  return NULL;
}

static void
net_toggle_real_sync (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);

  shell_actor_set_visible (CLUTTER_ACTOR (self),
                             priv->client &&
                             nm_client_networking_get_enabled (priv->client) &&
                             g_hash_table_size (priv->items) > 0);
  net_toggle_update_items_visibility (self);
  NET_TOGGLE_GET_CLASS (self)->update_checked (self);
  g_binding_group_set_source (priv->item_binding,
                              NET_TOGGLE_GET_CLASS (self)->get_primary_item (self));
}

static void
net_toggle_item_active_changed (ShellNetToggle *self)
{
  ShellNetMenuItem *source = net_toggle_get_primary_item_binding_source (self);

  /* Update the subtitle in case of a change from or to several active
   * items */
  if (source)
    net_menu_item_notify_name (source);
  net_toggle_sync (self);
}

static void
net_toggle_resort_item (ShellNetToggle *self,
                        GObject        *item)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  guint pos = net_item_sorter_upsert (&priv->sorter, item);

  shell_popup_menu_base_move_menu_item (SHELL_POPUP_MENU_BASE (priv->items_section), item, pos);
}

static void
on_toggle_item_name (GObject        *item,
                     GParamSpec     *pspec,
                     ShellNetToggle *self)
{
  net_toggle_resort_item (self, item);
}

static void
net_toggle_add_item (ShellNetToggle   *self,
                     gpointer         key,
                     ShellNetMenuItem *item)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  guint pos;

  g_return_if_fail (!g_hash_table_contains (priv->items, key));

  g_signal_connect_object (item, "notify::is-active",
                           G_CALLBACK (net_toggle_item_active_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (item, "notify::name", G_CALLBACK (on_toggle_item_name), self, 0);

  g_hash_table_insert (priv->items, g_object_ref (key), item);
  pos = net_item_sorter_upsert (&priv->sorter, item);
  shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (priv->items_section),
                                       G_OBJECT (item), pos);
  net_toggle_sync (self);
}

static void
net_toggle_remove_item (ShellNetToggle *self,
                        gpointer       key)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  ClutterActor *item = g_hash_table_lookup (priv->items, key);

  if (!item)
    return;

  net_item_sorter_delete (&priv->sorter, item);
  if (net_toggle_get_primary_item_binding_source (self) == (ShellNetMenuItem *) item)
    g_binding_group_set_source (priv->item_binding, NULL);
  g_hash_table_remove (priv->items, key);
  clutter_actor_destroy (item);

  net_toggle_sync (self);
}

static void
net_toggle_clear_items (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  GHashTableIter iter;
  gpointer item;

  g_binding_group_set_source (priv->item_binding, NULL);

  g_hash_table_iter_init (&iter, priv->items);
  while (g_hash_table_iter_next (&iter, NULL, &item))
    {
      net_item_sorter_delete (&priv->sorter, item);
      g_hash_table_iter_remove (&iter);
      clutter_actor_destroy (item);
    }
}

static void
net_toggle_real_set_client (ShellNetToggle *self,
                            NMClient       *client)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);

  if (priv->client)
    g_signal_handlers_disconnect_by_data (priv->client, self);

  g_set_object (&priv->client, client);
  if (priv->client)
    g_signal_connect_object (priv->client, "notify::networking-enabled",
                             G_CALLBACK (net_toggle_sync), self, G_CONNECT_SWAPPED);

  net_toggle_clear_items (self);

  if (priv->client)
    NET_TOGGLE_GET_CLASS (self)->load_initial_items (self);
  net_toggle_sync (self);
}

void
net_toggle_set_client (ShellNetToggle *self,
                       NMClient       *client)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);

  if (priv->client == client)
    return;

  NET_TOGGLE_GET_CLASS (self)->set_client (self, client);
}

static void
on_toggle_clicked (ShellNetToggle *self)
{
  NET_TOGGLE_GET_CLASS (self)->activate_toggle (self);
}

static void
on_item_binding_source (ShellNetToggle *self)
{
  g_autofree char *title = NET_TOGGLE_GET_CLASS (self)->get_default_name (self);

  g_object_set (self, "title", title, NULL);
}

static gboolean
transform_subtitle (GBinding     *binding,
                    const GValue *from,
                    GValue       *to,
                    gpointer      user_data)
{
  ShellNetToggle *self = user_data;

  g_value_take_string (to, NET_TOGGLE_GET_CLASS (self)->transform_subtitle (self,
                                                                             g_value_get_string (from)));
  return TRUE;
}

static void
net_toggle_dispose (GObject *object)
{
  ShellNetToggle *self = NET_TOGGLE (object);
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);

  /* Subclasses have already freed what their get_default_name reads */
  if (priv->item_binding)
    {
      g_signal_handlers_disconnect_by_data (priv->item_binding, self);
      g_binding_group_set_source (priv->item_binding, NULL);
    }
  g_clear_object (&priv->item_binding);

  if (priv->client)
    g_signal_handlers_disconnect_by_data (priv->client, self);
  g_clear_object (&priv->client);
  g_clear_pointer (&priv->items, g_hash_table_unref);
  net_item_sorter_clear (&priv->sorter);

  G_OBJECT_CLASS (net_toggle_parent_class)->dispose (object);
}

static void
net_toggle_class_init (ShellNetToggleClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = net_toggle_dispose;
  G_OBJECT_CLASS (klass)->constructed = net_toggle_constructed;

  klass->setup = net_toggle_real_setup;
  klass->set_client = net_toggle_real_set_client;
  klass->transform_subtitle = net_toggle_real_transform_subtitle;
  klass->update_checked = net_toggle_real_update_checked;
  klass->get_primary_item = net_toggle_real_get_primary_item;
  klass->sync = net_toggle_real_sync;
  klass->activate_toggle = net_toggle_real_activate_toggle;

  toggle_signals[TOGGLE_ACTIVATION_FAILED] =
    g_signal_new ("activation-failed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
net_toggle_real_setup (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);
  ShellPopupMenuBase *menu = net_toggle_get_menu (self);

  priv->items_section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (priv->items_section), -1);

  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);

  priv->item_binding = g_binding_group_new ();
  g_binding_group_bind (priv->item_binding, "icon-name", self, "icon-name", G_BINDING_DEFAULT);
  g_binding_group_bind_full (priv->item_binding, "name", self, "subtitle", G_BINDING_DEFAULT,
                             transform_subtitle, NULL, self, NULL);
  g_signal_connect_object (priv->item_binding, "notify::source",
                           G_CALLBACK (on_item_binding_source), self, G_CONNECT_SWAPPED);

  g_signal_connect (self, "clicked", G_CALLBACK (on_toggle_clicked), NULL);
}

static void
net_toggle_constructed (GObject *object)
{
  G_OBJECT_CLASS (net_toggle_parent_class)->constructed (object);

  /* The menu exists once the toggle is constructed */
  NET_TOGGLE_GET_CLASS (object)->setup (NET_TOGGLE (object));
}

static void
net_toggle_init (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);

  priv->items = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
  net_item_sorter_init (&priv->sorter, net_sort_by_name, TRUE);
}

/* VPN */

struct _ShellNetVpnToggle
{
  ShellNetToggle parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellNetVpnToggle, net_vpn_toggle, NET_TYPE_TOGGLE)

static void net_vpn_toggle_setup (ShellNetToggle *toggle);

static GHashTable *
net_toggle_get_items (ShellNetToggle *self)
{
  ShellNetTogglePrivate *priv = net_toggle_get_instance_private (self);

  return priv->items;
}

static gboolean
should_handle_vpn_connection (NMConnection *connection)
{
  NMSettingConnection *setting = nm_connection_get_setting_connection (connection);
  const char *type;

  if (!setting)
    return FALSE;

  /* Ignore port connections */
  if (nm_setting_connection_get_controller (setting))
    return FALSE;

  type = nm_setting_connection_get_connection_type (setting);
  return g_strcmp0 (type, NM_SETTING_VPN_SETTING_NAME) == 0 ||
         g_strcmp0 (type, NM_SETTING_WIREGUARD_SETTING_NAME) == 0;
}

static void
net_vpn_toggle_sync_active_connections (ShellNetVpnToggle *self)
{
  NMClient *client = net_toggle_get_client (NET_TOGGLE (self));
  GHashTable *items = net_toggle_get_items (NET_TOGGLE (self));
  const GPtrArray *active_connections = nm_client_get_active_connections (client);
  GHashTableIter iter;
  gpointer item;
  guint i;

  g_hash_table_iter_init (&iter, items);
  while (g_hash_table_iter_next (&iter, NULL, &item))
    net_menu_item_set_active_connection (item, NULL);

  for (i = 0; active_connections && i < active_connections->len; i++)
    {
      NMActiveConnection *active = active_connections->pdata[i];
      NMRemoteConnection *connection = nm_active_connection_get_connection (active);

      if (!connection || !should_handle_vpn_connection (NM_CONNECTION (connection)))
        continue;

      item = g_hash_table_lookup (items, connection);
      if (item)
        net_menu_item_set_active_connection (item, active);
    }
}

static void
net_vpn_toggle_activate_connection (gpointer      owner,
                                    NMConnection *connection)
{
  NMClient *client = net_toggle_get_client (NET_TOGGLE (owner));

  nm_client_activate_connection_async (client, connection, NULL, NULL, NULL, NULL, NULL);
}

static void
net_vpn_toggle_deactivate_connection (gpointer            owner,
                                      NMActiveConnection *active_connection)
{
  NMClient *client = net_toggle_get_client (NET_TOGGLE (owner));

  nm_client_deactivate_connection_async (client, active_connection, NULL, NULL, NULL);
}

static void
on_vpn_connection_changed (NMConnection      *connection,
                           ShellNetVpnToggle *self)
{
  ShellNetConnectionItem *item = g_hash_table_lookup (net_toggle_get_items (NET_TOGGLE (self)), connection);

  if (item)
    net_connection_item_update_for_connection (item, connection);
}

static void
on_vpn_item_activation_failed (ShellNetVpnToggle *self)
{
  g_signal_emit (self, toggle_signals[TOGGLE_ACTIVATION_FAILED], 0);
}

static void
net_vpn_toggle_add_connection (ShellNetVpnToggle *self,
                               NMConnection      *connection)
{
  ShellNetVpnConnectionItem *item;

  if (g_hash_table_contains (net_toggle_get_items (NET_TOGGLE (self)), connection))
    return;

  if (!should_handle_vpn_connection (connection))
    return;

  g_signal_connect_object (connection, "changed", G_CALLBACK (on_vpn_connection_changed), self, 0);

  item = g_object_new (NET_TYPE_VPN_CONNECTION_ITEM, NULL);
  net_connection_item_setup (NET_CONNECTION_ITEM (item), self,
                             net_vpn_toggle_activate_connection,
                             net_vpn_toggle_deactivate_connection,
                             connection);
  g_signal_connect_object (item, "activation-failed",
                           G_CALLBACK (on_vpn_item_activation_failed), self, G_CONNECT_SWAPPED);
  net_toggle_add_item (NET_TOGGLE (self), connection, NET_MENU_ITEM (item));

  /* NetworkManager emits connection-added after notify::active-connections,
   * so sync once more */
  net_vpn_toggle_sync_active_connections (self);
}

static void
on_vpn_connection_added (NMClient           *client,
                         NMRemoteConnection *connection,
                         ShellNetVpnToggle  *self)
{
  net_vpn_toggle_add_connection (self, NM_CONNECTION (connection));
}

static void
on_vpn_connection_removed (NMClient           *client,
                           NMRemoteConnection *connection,
                           ShellNetVpnToggle  *self)
{
  net_toggle_remove_item (NET_TOGGLE (self), connection);
  g_signal_handlers_disconnect_by_func (connection, on_vpn_connection_changed, self);
}

static void
net_vpn_toggle_set_client (ShellNetToggle *toggle,
                           NMClient       *client)
{
  NET_TOGGLE_CLASS (net_vpn_toggle_parent_class)->set_client (toggle, client);

  if (!client)
    return;

  g_signal_connect_object (client, "connection-added",
                           G_CALLBACK (on_vpn_connection_added), toggle, 0);
  g_signal_connect_object (client, "connection-removed",
                           G_CALLBACK (on_vpn_connection_removed), toggle, 0);
  g_signal_connect_object (client, "notify::active-connections",
                           G_CALLBACK (net_vpn_toggle_sync_active_connections), toggle,
                           G_CONNECT_SWAPPED);
}

static char *
net_vpn_toggle_get_default_name (ShellNetToggle *toggle)
{
  return g_strdup (_("VPN"));
}

static void
net_vpn_toggle_load_initial_items (ShellNetToggle *toggle)
{
  NMClient *client = net_toggle_get_client (toggle);
  const GPtrArray *connections = nm_client_get_connections (client);
  guint i;

  for (i = 0; connections && i < connections->len; i++)
    net_vpn_toggle_add_connection (NET_VPN_TOGGLE (toggle), connections->pdata[i]);

  net_vpn_toggle_sync_active_connections (NET_VPN_TOGGLE (toggle));
}

static void
net_vpn_toggle_dispose (GObject *object)
{
  GHashTable *items = net_toggle_get_items (NET_TOGGLE (object));

  /* The connections belong to the client, which may outlive this toggle;
   * its last unref resets their properties and emits on them */
  if (items)
    {
      GHashTableIter iter;
      gpointer connection;

      g_hash_table_iter_init (&iter, items);
      while (g_hash_table_iter_next (&iter, &connection, NULL))
        g_signal_handlers_disconnect_by_func (connection, on_vpn_connection_changed, object);
    }

  G_OBJECT_CLASS (net_vpn_toggle_parent_class)->dispose (object);
}

static void
net_vpn_toggle_class_init (ShellNetVpnToggleClass *klass)
{
  NET_TOGGLE_CLASS (klass)->setup = net_vpn_toggle_setup;
  ShellNetToggleClass *toggle_class = NET_TOGGLE_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = net_vpn_toggle_dispose;

  toggle_class->set_client = net_vpn_toggle_set_client;
  toggle_class->get_default_name = net_vpn_toggle_get_default_name;
  toggle_class->load_initial_items = net_vpn_toggle_load_initial_items;
}

static void
net_vpn_toggle_setup (ShellNetToggle *toggle)
{
  NET_TOGGLE_CLASS (net_vpn_toggle_parent_class)->setup (toggle);
  {
    ShellNetVpnToggle *self = (ShellNetVpnToggle *) toggle;

    ShellPopupMenuBase *menu = net_toggle_get_menu (NET_TOGGLE (self));

    shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu), "network-vpn-symbolic",
                                        _("VPN"), NULL);
    g_object_set (self, "menu-button-accessible-name", _("Open VPN menu"), NULL);
    shell_popup_menu_base_add_settings_action (menu, _("VPN Settings"), "nitronic-network-panel.desktop");
  }
}

static void
net_vpn_toggle_init (ShellNetVpnToggle *self)
{
}

/* NetDeviceToggle: devices of one type */

typedef struct
{
  NMDeviceType device_type;
  GPtrArray *devices;
  GHashTable *device_names; /* NMDevice → name */
} ShellNetDeviceTogglePrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNetDeviceToggle, net_device_toggle, NET_TYPE_TOGGLE)

static void
item_set_device_name (ShellNetMenuItem *item,
                      const char       *name)
{
  if (NET_IS_DEVICE_ITEM (item))
    net_device_item_set_device_name (NET_DEVICE_ITEM (item), name);
  else if (NET_IS_WIRELESS_DEVICE_ITEM (item))
    net_wireless_device_item_set_device_name (NET_WIRELESS_DEVICE_ITEM (item), name);
}

static char *
net_device_toggle_get_default_name (ShellNetToggle *toggle)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (NET_DEVICE_TOGGLE (toggle));
  g_auto (GStrv) names = NULL;
  char *name;

  if (priv->devices->len == 0)
    return NULL;

  names = nm_device_disambiguate_names ((NMDevice **) priv->devices->pdata, 1);
  name = names ? g_strdup (names[0]) : NULL;
  return name;
}

static char *
net_device_toggle_transform_subtitle (ShellNetToggle *toggle,
                                      const char     *source)
{
  g_autofree char *subtitle =
    NET_TOGGLE_CLASS (net_device_toggle_parent_class)->transform_subtitle (toggle, source);
  g_autofree char *title = NULL;

  g_object_get (toggle, "title", &title, NULL);
  if (g_strcmp0 (subtitle, title) == 0)
    return NULL;

  return g_steal_pointer (&subtitle);
}

static gboolean
net_device_toggle_real_should_show_device (ShellNetDeviceToggle *self,
                                           NMDevice             *device)
{
  switch (nm_device_get_state (device))
    {
    case NM_DEVICE_STATE_DISCONNECTED:
    case NM_DEVICE_STATE_ACTIVATED:
    case NM_DEVICE_STATE_DEACTIVATING:
    case NM_DEVICE_STATE_PREPARE:
    case NM_DEVICE_STATE_CONFIG:
    case NM_DEVICE_STATE_IP_CONFIG:
    case NM_DEVICE_STATE_IP_CHECK:
    case NM_DEVICE_STATE_SECONDARIES:
    case NM_DEVICE_STATE_NEED_AUTH:
    case NM_DEVICE_STATE_FAILED:
      return TRUE;
    case NM_DEVICE_STATE_UNMANAGED:
    case NM_DEVICE_STATE_UNAVAILABLE:
    default:
      return FALSE;
    }
}

static void
net_device_toggle_sync_device_names (ShellNetDeviceToggle *self)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (self);
  GHashTable *items = net_toggle_get_items (NET_TOGGLE (self));
  g_auto (GStrv) names = NULL;
  guint i;

  g_hash_table_remove_all (priv->device_names);
  if (priv->devices->len == 0)
    return;

  names = nm_device_disambiguate_names ((NMDevice **) priv->devices->pdata, priv->devices->len);
  for (i = 0; names && i < priv->devices->len; i++)
    {
      NMDevice *device = priv->devices->pdata[i];
      ShellNetMenuItem *item = g_hash_table_lookup (items, device);

      g_hash_table_insert (priv->device_names, device, g_strdup (names[i]));
      if (item)
        item_set_device_name (item, names[i]);
    }
}

static void
net_device_toggle_ensure_device_item (ShellNetDeviceToggle *self,
                                      NMDevice             *device)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (self);
  ShellNetMenuItem *item;
  const char *name;

  if (g_hash_table_contains (net_toggle_get_items (NET_TOGGLE (self)), device))
    return;

  item = NET_DEVICE_TOGGLE_GET_CLASS (self)->create_device_item (self, device);
  name = g_hash_table_lookup (priv->device_names, device);
  item_set_device_name (item, name ? name : "");
  net_toggle_add_item (NET_TOGGLE (self), device, item);
}

static void
net_device_toggle_sync_device_item (ShellNetDeviceToggle *self,
                                    NMDevice             *device)
{
  if (NET_DEVICE_TOGGLE_GET_CLASS (self)->should_show_device (self, device))
    net_device_toggle_ensure_device_item (self, device);
  else
    net_toggle_remove_item (NET_TOGGLE (self), device);
}

static void
on_device_state_notify (NMDevice             *device,
                        GParamSpec           *pspec,
                        ShellNetDeviceToggle *self)
{
  net_device_toggle_sync_device_item (self, device);
}

static void
on_device_state_changed (NMDevice             *device,
                         guint                new_state,
                         guint                old_state,
                         guint                reason,
                         ShellNetDeviceToggle *self)
{
  if (new_state == old_state)
    {
      g_info ("Network: %s emitted state-changed without actually changing state",
              nm_device_get_iface (device));
      return;
    }

  /* Tell the user when activation fails, unless for missing secrets,
   * which means they cancelled the agent dialog */
  if (new_state == NM_DEVICE_STATE_FAILED && reason != NM_DEVICE_STATE_REASON_NO_SECRETS)
    g_signal_emit (self, toggle_signals[TOGGLE_ACTIVATION_FAILED], 0);
}

static void
net_device_toggle_add_device (ShellNetDeviceToggle *self,
                              NMDevice             *device)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (self);

  if (g_ptr_array_find (priv->devices, device, NULL))
    return;

  if (nm_device_get_device_type (device) != priv->device_type)
    return;

  g_signal_connect_object (device, "state-changed", G_CALLBACK (on_device_state_changed), self, 0);
  g_signal_connect_object (device, "notify::interface",
                           G_CALLBACK (net_device_toggle_sync_device_names), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (device, "notify::state", G_CALLBACK (on_device_state_notify), self, 0);

  g_ptr_array_add (priv->devices, g_object_ref (device));
  net_device_toggle_sync_device_item (self, device);
}

static void
net_device_toggle_remove_device (ShellNetDeviceToggle *self,
                                 NMDevice             *device)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (self);
  guint index;

  if (!g_ptr_array_find (priv->devices, device, &index))
    return;

  g_signal_handlers_disconnect_by_data (device, self);
  net_toggle_remove_item (NET_TOGGLE (self), device);
  g_ptr_array_remove_index (priv->devices, index);
}

static void
on_device_added (NMClient             *client,
                 NMDevice             *device,
                 ShellNetDeviceToggle *self)
{
  net_device_toggle_add_device (self, device);
  net_device_toggle_sync_device_names (self);
}

static void
on_device_removed (NMClient             *client,
                   NMDevice             *device,
                   ShellNetDeviceToggle *self)
{
  net_device_toggle_remove_device (self, device);
  net_device_toggle_sync_device_names (self);
}

static void
net_device_toggle_clear_devices (ShellNetDeviceToggle *self)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (self);
  guint i;

  for (i = 0; i < priv->devices->len; i++)
    g_signal_handlers_disconnect_by_data (priv->devices->pdata[i], self);
  g_ptr_array_set_size (priv->devices, 0);
}

static void
net_device_toggle_set_client (ShellNetToggle *toggle,
                              NMClient       *client)
{
  net_device_toggle_clear_devices (NET_DEVICE_TOGGLE (toggle));

  NET_TOGGLE_CLASS (net_device_toggle_parent_class)->set_client (toggle, client);

  if (!client)
    return;

  g_signal_connect_object (client, "device-added", G_CALLBACK (on_device_added), toggle, 0);
  g_signal_connect_object (client, "device-removed", G_CALLBACK (on_device_removed), toggle, 0);
}

static void
net_device_toggle_load_initial_items (ShellNetToggle *toggle)
{
  const GPtrArray *devices = nm_client_get_devices (net_toggle_get_client (toggle));
  guint i;

  for (i = 0; devices && i < devices->len; i++)
    net_device_toggle_add_device (NET_DEVICE_TOGGLE (toggle), devices->pdata[i]);
  net_device_toggle_sync_device_names (NET_DEVICE_TOGGLE (toggle));
}

static void
net_device_toggle_sync (ShellNetToggle *toggle)
{
  GHashTable *items = net_toggle_get_items (toggle);
  guint n_items = g_hash_table_size (items);
  GHashTableIter iter;
  gpointer item;

  NET_TOGGLE_CLASS (net_device_toggle_parent_class)->sync (toggle);

  g_hash_table_iter_init (&iter, items);
  while (g_hash_table_iter_next (&iter, NULL, &item))
    g_object_set (item, "single-device-mode", n_items == 1, NULL);
}

static void
net_device_toggle_dispose (GObject *object)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (NET_DEVICE_TOGGLE (object));

  if (priv->devices)
    net_device_toggle_clear_devices (NET_DEVICE_TOGGLE (object));
  g_clear_pointer (&priv->devices, g_ptr_array_unref);
  g_clear_pointer (&priv->device_names, g_hash_table_unref);

  G_OBJECT_CLASS (net_device_toggle_parent_class)->dispose (object);
}

static void
net_device_toggle_class_init (ShellNetDeviceToggleClass *klass)
{
  ShellNetToggleClass *toggle_class = NET_TOGGLE_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = net_device_toggle_dispose;

  toggle_class->set_client = net_device_toggle_set_client;
  toggle_class->get_default_name = net_device_toggle_get_default_name;
  toggle_class->transform_subtitle = net_device_toggle_transform_subtitle;
  toggle_class->load_initial_items = net_device_toggle_load_initial_items;
  toggle_class->sync = net_device_toggle_sync;

  klass->should_show_device = net_device_toggle_real_should_show_device;
}

static void
net_device_toggle_init (ShellNetDeviceToggle *self)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (self);

  priv->devices = g_ptr_array_new_with_free_func (g_object_unref);
  priv->device_names = g_hash_table_new_full (NULL, NULL, NULL, g_free);
}

static void
net_device_toggle_setup (ShellNetDeviceToggle *self,
                         NMDeviceType         device_type,
                         const char           *header_icon,
                         const char           *header,
                         const char           *accessible_name)
{
  ShellNetDeviceTogglePrivate *priv = net_device_toggle_get_instance_private (self);
  ShellPopupMenuBase *menu = net_toggle_get_menu (NET_TOGGLE (self));

  priv->device_type = device_type;
  shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu), header_icon, header, NULL);
  g_object_set (self, "menu-button-accessible-name", accessible_name, NULL);
}

/* Wi-Fi */

typedef struct _ShellNetWirelessToggle ShellNetWirelessToggle;

typedef struct
{
  ShellNetWirelessToggle *toggle; /* weak */
  NMDeviceWifi *device;
  gint64 last_scan;
  guint poll_id;
} ScanRequest;

struct _ShellNetWirelessToggle
{
  ShellNetDeviceToggle parent_instance;

  ShellSpinner *scanning_spinner;
  guint scan_timeout_id;
  GList *scans;
  GBinding *checked_binding;
  GBinding *reactive_binding;
};

G_DEFINE_FINAL_TYPE (ShellNetWirelessToggle, net_wireless_toggle, NET_TYPE_DEVICE_TOGGLE)

static void net_wireless_toggle_setup (ShellNetToggle *toggle);

static void
scan_request_finish (ScanRequest *request)
{
  ShellNetWirelessToggle *self = request->toggle;

  g_clear_handle_id (&request->poll_id, g_source_remove);
  g_clear_object (&request->device);

  if (self)
    {
      g_object_remove_weak_pointer (G_OBJECT (self), (gpointer *) &request->toggle);
      self->scans = g_list_remove (self->scans, request);
      if (!self->scans)
        shell_spinner_stop (self->scanning_spinner);
    }

  g_free (request);
}

/* The scan has ended when the last-scan time changes */
static gboolean
on_scan_poll (gpointer data)
{
  ScanRequest *request = data;

  if (request->toggle &&
      nm_device_wifi_get_last_scan (request->device) == request->last_scan)
    return G_SOURCE_CONTINUE;

  request->poll_id = 0;
  scan_request_finish (request);
  return G_SOURCE_REMOVE;
}

static void
on_scan_requested (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  ScanRequest *request = user_data;
  g_autoptr (GError) error = NULL;

  if (!nm_device_wifi_request_scan_finish (NM_DEVICE_WIFI (source), result, &error))
    {
      g_warning ("Network: failed to scan for Wi-Fi networks: %s", error->message);
      scan_request_finish (request);
      return;
    }

  if (!request->toggle)
    {
      scan_request_finish (request);
      return;
    }

  request->poll_id = g_timeout_add (1500, on_scan_poll, request);
  g_source_set_name_by_id (request->poll_id, "[nitronic-shell] wireless scan poll");
}

static void
net_wireless_toggle_scan_devices (ShellNetWirelessToggle *self)
{
  NMClient *client = net_toggle_get_client (NET_TOGGLE (self));
  GHashTable *items = net_toggle_get_items (NET_TOGGLE (self));
  GHashTableIter iter;
  gpointer device;

  if (!client || !nm_client_wireless_get_enabled (client))
    return;

  if (g_hash_table_size (items) == 0)
    return;

  shell_spinner_play (self->scanning_spinner);

  g_hash_table_iter_init (&iter, items);
  while (g_hash_table_iter_next (&iter, &device, NULL))
    {
      ScanRequest *request = g_new0 (ScanRequest, 1);

      request->toggle = self;
      g_object_add_weak_pointer (G_OBJECT (self), (gpointer *) &request->toggle);
      request->device = g_object_ref (device);
      request->last_scan = nm_device_wifi_get_last_scan (device);
      self->scans = g_list_prepend (self->scans, request);

      nm_device_wifi_request_scan_async (device, NULL, on_scan_requested, request);
    }
}

static gboolean
on_scan_timeout (gpointer data)
{
  net_wireless_toggle_scan_devices (data);
  return G_SOURCE_CONTINUE;
}

static void
on_wireless_menu_open_state (ShellPopupMenuBase     *menu,
                             gboolean               open,
                             ShellNetWirelessToggle *self)
{
  if (open)
    {
      g_clear_handle_id (&self->scan_timeout_id, g_source_remove);
      self->scan_timeout_id = g_timeout_add_seconds (WIFI_SCAN_FREQUENCY, on_scan_timeout, self);
      g_source_set_name_by_id (self->scan_timeout_id, "[nitronic-shell] wireless scan");
      net_wireless_toggle_scan_devices (self);
    }
  else
    {
      g_clear_handle_id (&self->scan_timeout_id, g_source_remove);
    }
}

static void
net_wireless_toggle_set_client (ShellNetToggle *toggle,
                                NMClient       *client)
{
  ShellNetWirelessToggle *self = NET_WIRELESS_TOGGLE (toggle);

  g_clear_pointer (&self->checked_binding, g_binding_unbind);
  g_clear_pointer (&self->reactive_binding, g_binding_unbind);

  NET_TOGGLE_CLASS (net_wireless_toggle_parent_class)->set_client (toggle, client);

  if (!client)
    return;

  self->checked_binding = g_object_bind_property (client, "wireless-enabled", self, "checked",
                                                  G_BINDING_SYNC_CREATE);
  self->reactive_binding = g_object_bind_property (client, "wireless-hardware-enabled",
                                                   self, "reactive", G_BINDING_SYNC_CREATE);
}

static void
net_wireless_toggle_activate_toggle (ShellNetToggle *toggle)
{
  ShellNetMenuItem *primary = net_toggle_get_primary_item_binding_source (toggle);
  NMClient *client = net_toggle_get_client (toggle);

  if (primary && NET_IS_WIRELESS_DEVICE_ITEM (primary) &&
      net_wireless_device_item_get_is_hotspot (NET_WIRELESS_DEVICE_ITEM (primary)))
    {
      shell_popup_base_menu_item_activate (SHELL_POPUP_BASE_MENU_ITEM (primary), NULL);
      return;
    }

  if (!client)
    return;

  nm_client_dbus_set_property (client, NM_DBUS_PATH, NM_DBUS_INTERFACE, "WirelessEnabled",
                               g_variant_new_boolean (!nm_client_wireless_get_enabled (client)),
                               2000, NULL, NULL, NULL);
}

static ShellNetMenuItem *
net_wireless_toggle_create_device_item (ShellNetDeviceToggle *toggle,
                                        NMDevice             *device)
{
  return NET_MENU_ITEM (net_wireless_device_item_new (net_toggle_get_client (NET_TOGGLE (toggle)),
                                                      device));
}

static void
net_wireless_toggle_update_checked (ShellNetToggle *toggle)
{
  /* handled by a property binding */
}

static ShellNetMenuItem *
net_wireless_toggle_get_primary_item (ShellNetToggle *toggle)
{
  GHashTableIter iter;
  gpointer item;

  g_hash_table_iter_init (&iter, net_toggle_get_items (toggle));
  while (g_hash_table_iter_next (&iter, NULL, &item))
    {
      if (net_wireless_device_item_get_is_hotspot (item))
        return item;
    }

  return NET_TOGGLE_CLASS (net_wireless_toggle_parent_class)->get_primary_item (toggle);
}

static gboolean
net_wireless_toggle_should_show_device (ShellNetDeviceToggle *toggle,
                                        NMDevice             *device)
{
  /* don't disappear while Wi-Fi is turned off */
  if (nm_device_get_state (device) == NM_DEVICE_STATE_UNAVAILABLE)
    return TRUE;

  return NET_DEVICE_TOGGLE_CLASS (net_wireless_toggle_parent_class)->should_show_device (toggle, device);
}

static void
net_wireless_toggle_dispose (GObject *object)
{
  ShellNetWirelessToggle *self = NET_WIRELESS_TOGGLE (object);

  g_clear_handle_id (&self->scan_timeout_id, g_source_remove);
  while (self->scans)
    {
      ScanRequest *request = self->scans->data;

      g_object_remove_weak_pointer (object, (gpointer *) &request->toggle);
      request->toggle = NULL;
      self->scans = g_list_delete_link (self->scans, self->scans);
    }
  g_clear_pointer (&self->checked_binding, g_binding_unbind);
  g_clear_pointer (&self->reactive_binding, g_binding_unbind);

  G_OBJECT_CLASS (net_wireless_toggle_parent_class)->dispose (object);
}

static void
net_wireless_toggle_class_init (ShellNetWirelessToggleClass *klass)
{
  NET_TOGGLE_CLASS (klass)->setup = net_wireless_toggle_setup;
  ShellNetToggleClass *toggle_class = NET_TOGGLE_CLASS (klass);
  ShellNetDeviceToggleClass *device_toggle_class = NET_DEVICE_TOGGLE_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = net_wireless_toggle_dispose;

  toggle_class->set_client = net_wireless_toggle_set_client;
  toggle_class->activate_toggle = net_wireless_toggle_activate_toggle;
  toggle_class->update_checked = net_wireless_toggle_update_checked;
  toggle_class->get_primary_item = net_wireless_toggle_get_primary_item;

  device_toggle_class->create_device_item = net_wireless_toggle_create_device_item;
  device_toggle_class->should_show_device = net_wireless_toggle_should_show_device;
}

static void
net_wireless_toggle_setup (ShellNetToggle *toggle)
{
  NET_TOGGLE_CLASS (net_wireless_toggle_parent_class)->setup (toggle);
  {
    ShellNetWirelessToggle *self = (ShellNetWirelessToggle *) toggle;

    ShellNetTogglePrivate *toggle_priv = net_toggle_get_instance_private (NET_TOGGLE (self));
    ShellPopupMenuBase *menu = net_toggle_get_menu (NET_TOGGLE (self));

    net_device_toggle_setup (NET_DEVICE_TOGGLE (self), NM_DEVICE_TYPE_WIFI,
                             "network-wireless-symbolic", _("Wi–Fi"), _("Open Wi–Fi menu"));

    g_binding_group_bind (toggle_priv->item_binding, "is-hotspot", self, "menu-enabled",
                          G_BINDING_INVERT_BOOLEAN);

    self->scanning_spinner = shell_spinner_new (16, FALSE, FALSE);
    g_signal_connect_object (menu, "open-state-changed",
                             G_CALLBACK (on_wireless_menu_open_state), self, 0);

    shell_quick_toggle_menu_add_header_suffix (SHELL_QUICK_TOGGLE_MENU (menu),
                                               CLUTTER_ACTOR (self->scanning_spinner));
    shell_popup_menu_base_add_settings_action (menu, _("All Networks"), "nitronic-wifi-panel.desktop");
  }
}

static void
net_wireless_toggle_init (ShellNetWirelessToggle *self)
{
}

/* Wired */

struct _ShellNetWiredToggle
{
  ShellNetDeviceToggle parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellNetWiredToggle, net_wired_toggle, NET_TYPE_DEVICE_TOGGLE)

static void net_wired_toggle_setup (ShellNetToggle *toggle);

static ShellNetMenuItem *
create_device_item_of_type (ShellNetDeviceToggle *toggle,
                            NMDevice             *device,
                            GType                type)
{
  ShellNetDeviceItem *item = g_object_new (type, "activatable", FALSE, NULL);

  net_device_item_setup (item, net_toggle_get_client (NET_TOGGLE (toggle)), device);
  return NET_MENU_ITEM (item);
}

static ShellNetMenuItem *
net_wired_toggle_create_device_item (ShellNetDeviceToggle *toggle,
                                     NMDevice             *device)
{
  return create_device_item_of_type (toggle, device, NET_TYPE_WIRED_DEVICE_ITEM);
}

static void
net_wired_toggle_class_init (ShellNetWiredToggleClass *klass)
{
  NET_TOGGLE_CLASS (klass)->setup = net_wired_toggle_setup;
  NET_DEVICE_TOGGLE_CLASS (klass)->create_device_item = net_wired_toggle_create_device_item;
}

static void
net_wired_toggle_setup (ShellNetToggle *toggle)
{
  NET_TOGGLE_CLASS (net_wired_toggle_parent_class)->setup (toggle);
  {
    ShellNetWiredToggle *self = (ShellNetWiredToggle *) toggle;

    net_device_toggle_setup (NET_DEVICE_TOGGLE (self), NM_DEVICE_TYPE_ETHERNET,
                             "network-wired-symbolic", _("Wired Connections"),
                             _("Open wired connections menu"));
    shell_popup_menu_base_add_settings_action (net_toggle_get_menu (NET_TOGGLE (self)),
                                               _("Wired Settings"), "nitronic-network-panel.desktop");
  }
}

static void
net_wired_toggle_init (ShellNetWiredToggle *self)
{
}

/* Bluetooth tethering */

struct _ShellNetBtToggle
{
  ShellNetDeviceToggle parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellNetBtToggle, net_bt_toggle, NET_TYPE_DEVICE_TOGGLE)

static void net_bt_toggle_setup (ShellNetToggle *toggle);

static ShellNetMenuItem *
net_bt_toggle_create_device_item (ShellNetDeviceToggle *toggle,
                                  NMDevice             *device)
{
  ShellNetMenuItem *item = create_device_item_of_type (toggle, device, NET_TYPE_BT_DEVICE_ITEM);

  g_signal_connect_object (device, "notify::name",
                           G_CALLBACK (net_menu_item_notify_name), item, G_CONNECT_SWAPPED);
  return item;
}

static char *
net_bt_toggle_get_default_name (ShellNetToggle *toggle)
{
  /* Translators: "Tether" from "Bluetooth Tether" */
  return g_strdup (_("Tether"));
}

static void
net_bt_toggle_class_init (ShellNetBtToggleClass *klass)
{
  NET_TOGGLE_CLASS (klass)->setup = net_bt_toggle_setup;
  NET_TOGGLE_CLASS (klass)->get_default_name = net_bt_toggle_get_default_name;
  NET_DEVICE_TOGGLE_CLASS (klass)->create_device_item = net_bt_toggle_create_device_item;
}

static void
net_bt_toggle_setup (ShellNetToggle *toggle)
{
  NET_TOGGLE_CLASS (net_bt_toggle_parent_class)->setup (toggle);
  {
    ShellNetBtToggle *self = (ShellNetBtToggle *) toggle;

    net_device_toggle_setup (NET_DEVICE_TOGGLE (self), NM_DEVICE_TYPE_BT,
                             "network-cellular-symbolic", _("Bluetooth Tethers"),
                             _("Open Bluetooth tethers menu"));
    shell_popup_menu_base_add_settings_action (net_toggle_get_menu (NET_TOGGLE (self)),
                                               _("Bluetooth Settings"), "nitronic-network-panel.desktop");
  }
}

static void
net_bt_toggle_init (ShellNetBtToggle *self)
{
}

/* Mobile broadband */

struct _ShellNetModemToggle
{
  ShellNetDeviceToggle parent_instance;

  ShellPopupMenuItem *wwan_settings;
  ShellPopupMenuItem *legacy_settings;
};

G_DEFINE_FINAL_TYPE (ShellNetModemToggle, net_modem_toggle, NET_TYPE_DEVICE_TOGGLE)

static void net_modem_toggle_setup (ShellNetToggle *toggle);

static ShellNetMenuItem *
net_modem_toggle_create_device_item (ShellNetDeviceToggle *toggle,
                                     NMDevice             *device)
{
  ShellNetMenuItem *item = create_device_item_of_type (toggle, device, NET_TYPE_MODEM_DEVICE_ITEM);

  net_modem_device_item_setup (NET_MODEM_DEVICE_ITEM (item));
  return item;
}

static char *
net_modem_toggle_get_default_name (ShellNetToggle *toggle)
{
  /* Translators: "Mobile" from "Mobile Broadband" */
  return g_strdup (_("Mobile"));
}

static void
net_modem_toggle_sync (ShellNetToggle *toggle)
{
  ShellNetModemToggle *self = NET_MODEM_TOGGLE (toggle);
  gboolean use_wwan_panel = FALSE;
  GHashTableIter iter;
  gpointer item;

  NET_TOGGLE_CLASS (net_modem_toggle_parent_class)->sync (toggle);

  if (!self->wwan_settings)
    return;

  g_hash_table_iter_init (&iter, net_toggle_get_items (toggle));
  while (g_hash_table_iter_next (&iter, NULL, &item))
    {
      if (net_modem_device_item_get_wwan_panel_supported (item))
        use_wwan_panel = TRUE;
    }

  shell_actor_set_visible (CLUTTER_ACTOR (self->wwan_settings), use_wwan_panel);
  shell_actor_set_visible (CLUTTER_ACTOR (self->legacy_settings), !use_wwan_panel);
}

static void
net_modem_toggle_class_init (ShellNetModemToggleClass *klass)
{
  NET_TOGGLE_CLASS (klass)->setup = net_modem_toggle_setup;
  NET_TOGGLE_CLASS (klass)->get_default_name = net_modem_toggle_get_default_name;
  NET_TOGGLE_CLASS (klass)->sync = net_modem_toggle_sync;
  NET_DEVICE_TOGGLE_CLASS (klass)->create_device_item = net_modem_toggle_create_device_item;
}

static void
net_modem_toggle_setup (ShellNetToggle *toggle)
{
  NET_TOGGLE_CLASS (net_modem_toggle_parent_class)->setup (toggle);
  {
    ShellNetModemToggle *self = (ShellNetModemToggle *) toggle;

    ShellPopupMenuBase *menu = net_toggle_get_menu (NET_TOGGLE (self));
    const char *settings_label = _("Mobile Broadband Settings");

    net_device_toggle_setup (NET_DEVICE_TOGGLE (self), NM_DEVICE_TYPE_MODEM,
                             "network-cellular-symbolic", _("Mobile Connections"),
                             _("Open mobile connections menu"));

    self->wwan_settings = shell_popup_menu_base_add_settings_action (menu, settings_label,
                                                                     "nitronic-wwan-panel.desktop");
    self->legacy_settings = shell_popup_menu_base_add_settings_action (menu, settings_label,
                                                                       "nitronic-network-panel.desktop");
    net_modem_toggle_sync (NET_TOGGLE (self));
  }
}

static void
net_modem_toggle_init (ShellNetModemToggle *self)
{
}
