/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The network menu items: connections, devices with their connections
 * (wired, mobile broadband, Bluetooth tethering, Wi-Fi with its networks)
 * and VPN connections. Part of js/ui/status/network.js's replacement,
 * with shell-network.c and shell-network-toggles.c.
 */

#include "config.h"

#include "shell-network-private.h"
#include "shell-util.h"

/* NetMenuItem: an item that may stand for an active connection */

typedef struct
{
  NMActiveConnection *active_connection;
  gboolean radio_mode;
  char *name;
  char *icon_name;
} ShellNetMenuItemPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNetMenuItem, net_menu_item, SHELL_TYPE_POPUP_BASE_MENU_ITEM)

enum
{
  ITEM_PROP_0,
  ITEM_PROP_RADIO_MODE,
  ITEM_PROP_IS_ACTIVE,
  ITEM_PROP_NAME,
  ITEM_PROP_ICON_NAME,
  ITEM_N_PROPS
};

static GParamSpec *item_props[ITEM_N_PROPS];

static NMActiveConnection *
net_menu_item_get_active_connection (ShellNetMenuItem *self)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  return priv->active_connection;
}

static NMActiveConnectionState
net_menu_item_get_state (ShellNetMenuItem *self)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  return priv->active_connection
    ? nm_active_connection_get_state (priv->active_connection)
    : NM_ACTIVE_CONNECTION_STATE_DEACTIVATED;
}

gboolean
net_menu_item_get_is_active (ShellNetMenuItem *self)
{
  return net_menu_item_get_state (self) <= NM_ACTIVE_CONNECTION_STATE_ACTIVATED;
}

static gboolean
net_menu_item_get_radio_mode (ShellNetMenuItem *self)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  return priv->radio_mode;
}

static void
net_menu_item_set_radio_mode (ShellNetMenuItem *self,
                              gboolean         radio_mode)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  if (priv->radio_mode == !!radio_mode)
    return;

  priv->radio_mode = !!radio_mode;
  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_RADIO_MODE]);
}

static char *
net_menu_item_get_name (ShellNetMenuItem *self)
{
  return NET_MENU_ITEM_GET_CLASS (self)->get_name (self);
}

static char *
net_menu_item_get_icon_name (ShellNetMenuItem *self)
{
  return NET_MENU_ITEM_GET_CLASS (self)->get_icon_name (self);
}

static void
net_menu_item_sync (ShellNetMenuItem *self)
{
  NET_MENU_ITEM_GET_CLASS (self)->sync (self);
}

void
net_menu_item_notify_name (ShellNetMenuItem *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_NAME]);
}

static void
net_menu_item_notify_icon_name (ShellNetMenuItem *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_ICON_NAME]);
}

gint64
net_item_get_timestamp (gpointer item)
{
  return NET_MENU_ITEM_GET_CLASS (item)->get_timestamp (item);
}

int
net_sort_by_name (gpointer a,
                  gpointer b)
{
  g_autofree char *name_a = net_menu_item_get_name (a);
  g_autofree char *name_b = net_menu_item_get_name (b);

  return g_utf8_collate (name_a ? name_a : "", name_b ? name_b : "");
}

static char *
net_menu_item_real_get_name (ShellNetMenuItem *self)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  return g_strdup (priv->name);
}

static char *
net_menu_item_real_get_icon_name (ShellNetMenuItem *self)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  return g_strdup (priv->icon_name);
}

static gint64
net_menu_item_real_get_timestamp (ShellNetMenuItem *self)
{
  return 0;
}

static void
net_menu_item_real_sync (ShellNetMenuItem *self)
{
}

static void
net_menu_item_real_active_connection_state_changed (ShellNetMenuItem *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_IS_ACTIVE]);
  net_menu_item_notify_icon_name (self);

  net_menu_item_sync (self);
}

static void
on_active_connection_state (ShellNetMenuItem *self)
{
  NET_MENU_ITEM_GET_CLASS (self)->active_connection_state_changed (self);
}

void
net_menu_item_set_active_connection (ShellNetMenuItem   *self,
                                     NMActiveConnection *active_connection)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  if (priv->active_connection)
    g_signal_handlers_disconnect_by_data (priv->active_connection, self);

  g_set_object (&priv->active_connection, active_connection);

  if (priv->active_connection)
    g_signal_connect_swapped (priv->active_connection, "notify::state",
                              G_CALLBACK (on_active_connection_state), self);

  on_active_connection_state (self);
}

static void
net_menu_item_activate (ShellPopupBaseMenuItem *item,
                        ClutterEvent           *event)
{
  SHELL_POPUP_BASE_MENU_ITEM_CLASS (net_menu_item_parent_class)->activate (item,
    event ? event : (ClutterEvent *) clutter_get_current_event ());
}

static void
net_menu_item_dispose (GObject *object)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (NET_MENU_ITEM (object));

  if (priv->active_connection)
    g_signal_handlers_disconnect_by_data (priv->active_connection, object);
  g_clear_object (&priv->active_connection);

  G_OBJECT_CLASS (net_menu_item_parent_class)->dispose (object);
}

static void
net_menu_item_finalize (GObject *object)
{
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (NET_MENU_ITEM (object));

  g_free (priv->name);
  g_free (priv->icon_name);

  G_OBJECT_CLASS (net_menu_item_parent_class)->finalize (object);
}

static void
net_menu_item_get_property (GObject    *object,
                            guint       prop_id,
                            GValue     *value,
                            GParamSpec *pspec)
{
  ShellNetMenuItem *self = NET_MENU_ITEM (object);

  switch (prop_id)
    {
    case ITEM_PROP_RADIO_MODE:
      g_value_set_boolean (value, net_menu_item_get_radio_mode (self));
      break;
    case ITEM_PROP_IS_ACTIVE:
      g_value_set_boolean (value, net_menu_item_get_is_active (self));
      break;
    case ITEM_PROP_NAME:
      g_value_take_string (value, net_menu_item_get_name (self));
      break;
    case ITEM_PROP_ICON_NAME:
      g_value_take_string (value, net_menu_item_get_icon_name (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_menu_item_set_property (GObject      *object,
                            guint         prop_id,
                            const GValue *value,
                            GParamSpec   *pspec)
{
  ShellNetMenuItem *self = NET_MENU_ITEM (object);
  ShellNetMenuItemPrivate *priv = net_menu_item_get_instance_private (self);

  switch (prop_id)
    {
    case ITEM_PROP_RADIO_MODE:
      net_menu_item_set_radio_mode (self, g_value_get_boolean (value));
      break;
    case ITEM_PROP_NAME:
      if (g_set_str (&priv->name, g_value_get_string (value)))
        net_menu_item_notify_name (self);
      break;
    case ITEM_PROP_ICON_NAME:
      if (g_set_str (&priv->icon_name, g_value_get_string (value)))
        net_menu_item_notify_icon_name (self);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_menu_item_class_init (ShellNetMenuItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupBaseMenuItemClass *item_class = SHELL_POPUP_BASE_MENU_ITEM_CLASS (klass);

  object_class->dispose = net_menu_item_dispose;
  object_class->finalize = net_menu_item_finalize;
  object_class->get_property = net_menu_item_get_property;
  object_class->set_property = net_menu_item_set_property;

  item_class->activate = net_menu_item_activate;

  klass->get_name = net_menu_item_real_get_name;
  klass->get_icon_name = net_menu_item_real_get_icon_name;
  klass->get_timestamp = net_menu_item_real_get_timestamp;
  klass->sync = net_menu_item_real_sync;
  klass->active_connection_state_changed = net_menu_item_real_active_connection_state_changed;

  item_props[ITEM_PROP_RADIO_MODE] =
    g_param_spec_boolean ("radio-mode", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
  item_props[ITEM_PROP_IS_ACTIVE] =
    g_param_spec_boolean ("is-active", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  item_props[ITEM_PROP_NAME] =
    g_param_spec_string ("name", NULL, NULL, "",
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
  item_props[ITEM_PROP_ICON_NAME] =
    g_param_spec_string ("icon-name", NULL, NULL, "",
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, ITEM_N_PROPS, item_props);
}

static void
net_menu_item_init (ShellNetMenuItem *self)
{
}

/* NetSectionItem: an item holding a section that can collapse into a
 * submenu */

typedef struct
{
  ShellPopupMenuSection *main_section;
  ShellPopupSubMenuMenuItem *submenu_item;
  ShellPopupMenuSection *section;
  gboolean use_submenu;
} ShellNetSectionItemPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNetSectionItem, net_section_item, NET_TYPE_MENU_ITEM)

static ShellPopupMenuBase *
net_section_item_get_section (ShellNetSectionItem *self)
{
  ShellNetSectionItemPrivate *priv = net_section_item_get_instance_private (self);

  return SHELL_POPUP_MENU_BASE (priv->section);
}

static void
net_section_item_set_use_submenu (ShellNetSectionItem *self,
                                  gboolean            use_submenu)
{
  ShellNetSectionItemPrivate *priv = net_section_item_get_instance_private (self);
  ClutterActor *section_actor;
  ClutterActor *main_box, *sub_box;

  use_submenu = !!use_submenu;
  if (priv->use_submenu == use_submenu)
    return;

  priv->use_submenu = use_submenu;
  shell_actor_set_visible (CLUTTER_ACTOR (priv->submenu_item), use_submenu);

  section_actor = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (priv->section));
  main_box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (SHELL_POPUP_MENU_BASE (priv->main_section)));
  sub_box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (
    SHELL_POPUP_MENU_BASE (shell_popup_sub_menu_menu_item_get_menu (priv->submenu_item))));

  g_object_ref (section_actor);
  if (use_submenu)
    {
      clutter_actor_remove_child (main_box, section_actor);
      clutter_actor_add_child (sub_box, section_actor);
    }
  else
    {
      clutter_actor_remove_child (sub_box, section_actor);
      clutter_actor_add_child (main_box, section_actor);
    }
  g_object_unref (section_actor);
}

static void
on_parent_menu_closed (ShellNetSectionItem *self)
{
  ShellNetSectionItemPrivate *priv = net_section_item_get_instance_private (self);

  g_signal_emit_by_name (priv->main_section, "menu-closed");
}

static void
net_section_item_set_parent_menu (ShellPopupBaseMenuItem *item,
                                  ShellPopupMenuBase     *parent)
{
  ShellNetSectionItemPrivate *priv = net_section_item_get_instance_private (NET_SECTION_ITEM (item));

  SHELL_POPUP_BASE_MENU_ITEM_CLASS (net_section_item_parent_class)->set_parent_menu (item, parent);
  shell_popup_menu_base_set_parent_menu (SHELL_POPUP_MENU_BASE (priv->main_section), parent);

  if (parent)
    g_signal_connect_object (parent, "menu-closed",
                             G_CALLBACK (on_parent_menu_closed), item, G_CONNECT_SWAPPED);
}

static void
net_section_item_dispose (GObject *object)
{
  ShellNetSectionItemPrivate *priv = net_section_item_get_instance_private (NET_SECTION_ITEM (object));

  g_clear_object (&priv->section);
  g_clear_object (&priv->main_section);

  G_OBJECT_CLASS (net_section_item_parent_class)->dispose (object);
}

static void
net_section_item_class_init (ShellNetSectionItemClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = net_section_item_dispose;
  SHELL_POPUP_BASE_MENU_ITEM_CLASS (klass)->set_parent_menu = net_section_item_set_parent_menu;
}

static void
net_section_item_init (ShellNetSectionItem *self)
{
  ShellNetSectionItemPrivate *priv = net_section_item_get_instance_private (self);

  /* An empty container with no padding */
  st_widget_set_style_class_name (ST_WIDGET (self), "");
  st_widget_set_can_focus (ST_WIDGET (self), FALSE);

  /* An intermediate section, for submenu support */
  priv->main_section = shell_popup_menu_section_new ();
  clutter_actor_add_child (CLUTTER_ACTOR (self),
                           shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (priv->main_section)));

  priv->submenu_item = shell_popup_sub_menu_menu_item_new ("", TRUE);
  shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (priv->main_section),
                                       G_OBJECT (priv->submenu_item), -1);
  clutter_actor_hide (CLUTTER_ACTOR (priv->submenu_item));

  priv->section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (priv->main_section),
                                       G_OBJECT (priv->section), -1);

  /* Represents the item as a whole when shown */
  g_object_bind_property (self, "name",
                          shell_popup_sub_menu_menu_item_get_label (priv->submenu_item), "text",
                          G_BINDING_DEFAULT);
  g_object_bind_property (self, "icon-name",
                          shell_popup_sub_menu_menu_item_get_icon (priv->submenu_item), "icon-name",
                          G_BINDING_DEFAULT);
}

/* NetConnectionItem: one connection, to connect or disconnect */

typedef struct
{
  gpointer owner;
  ActivateConnectionFunc activate_connection;
  DeactivateConnectionFunc deactivate_connection;
  NMConnection *connection;
  StIcon *icon;
  StLabel *label;
  StLabel *subtitle;
} ShellNetConnectionItemPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNetConnectionItem, net_connection_item, NET_TYPE_MENU_ITEM)

static char *
net_connection_item_get_name (ShellNetMenuItem *item)
{
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (NET_CONNECTION_ITEM (item));

  return priv->connection ? g_strdup (nm_connection_get_id (priv->connection)) : NULL;
}

static gint64
net_connection_item_get_timestamp (ShellNetMenuItem *item)
{
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (NET_CONNECTION_ITEM (item));
  NMSettingConnection *setting =
    priv->connection ? nm_connection_get_setting_connection (priv->connection) : NULL;

  return setting ? (gint64) nm_setting_connection_get_timestamp (setting) : 0;
}

static void
net_connection_item_sync (ShellNetMenuItem *item)
{
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (NET_CONNECTION_ITEM (item));
  ClutterActor *actor = CLUTTER_ACTOR (item);
  g_autofree char *name = net_menu_item_get_name (item);
  gboolean active = net_menu_item_get_is_active (item);

  if (!priv->connection)
    return;

  st_label_set_text (priv->label, name ? name : "");

  if (net_menu_item_get_radio_mode (item))
    {
      st_label_set_text (priv->subtitle, "");
      clutter_actor_set_accessible_name (actor, name);
      clutter_actor_set_accessible_role (actor, ATK_ROLE_CHECK_MENU_ITEM);
      shell_popup_base_menu_item_set_ornament (SHELL_POPUP_BASE_MENU_ITEM (item),
                                               active ? SHELL_POPUP_ORNAMENT_DOT
                                                      : SHELL_POPUP_ORNAMENT_NO_DOT);
    }
  else
    {
      g_autofree char *accessible_name = NULL;

      if (active)
        /* Translators: %s is a device name like "MyPhone" */
        accessible_name = g_strdup_printf (_("Disconnect %s"), name);
      else
        /* Translators: %s is a device name like "MyPhone" */
        accessible_name = g_strdup_printf (_("Connect to %s"), name);

      clutter_actor_set_accessible_name (actor, accessible_name);
      st_label_set_text (priv->subtitle, active ? _("Disconnect") : _("Connect"));
      clutter_actor_set_accessible_role (actor, ATK_ROLE_MENU_ITEM);
      shell_popup_base_menu_item_set_ornament (SHELL_POPUP_BASE_MENU_ITEM (item),
                                               SHELL_POPUP_ORNAMENT_HIDDEN);
    }
}

static void
net_connection_item_activate (ShellPopupBaseMenuItem *item,
                              ClutterEvent           *event)
{
  ShellNetConnectionItem *self = NET_CONNECTION_ITEM (item);
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (self);
  NMActiveConnection *active_connection;

  SHELL_POPUP_BASE_MENU_ITEM_CLASS (net_connection_item_parent_class)->activate (item, event);

  active_connection = net_menu_item_get_active_connection (NET_MENU_ITEM (self));

  /* only activate in radio mode */
  if (net_menu_item_get_radio_mode (NET_MENU_ITEM (self)) && active_connection)
    return;

  if (!active_connection)
    priv->activate_connection (priv->owner, priv->connection);
  else
    priv->deactivate_connection (priv->owner, active_connection);

  net_menu_item_sync (NET_MENU_ITEM (self));
}

static void
net_connection_item_dispose (GObject *object)
{
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (NET_CONNECTION_ITEM (object));

  g_clear_object (&priv->connection);

  G_OBJECT_CLASS (net_connection_item_parent_class)->dispose (object);
}

static void
net_connection_item_class_init (ShellNetConnectionItemClass *klass)
{
  ShellNetMenuItemClass *item_class = NET_MENU_ITEM_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = net_connection_item_dispose;
  SHELL_POPUP_BASE_MENU_ITEM_CLASS (klass)->activate = net_connection_item_activate;

  item_class->get_name = net_connection_item_get_name;
  item_class->get_timestamp = net_connection_item_get_timestamp;
  item_class->sync = net_connection_item_sync;
}

static void
net_connection_item_init (ShellNetConnectionItem *self)
{
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  priv->icon = g_object_new (ST_TYPE_ICON,
                             "style-class", "popup-menu-icon",
                             "x-align", CLUTTER_ACTOR_ALIGN_END,
                             NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (priv->icon));

  priv->label = g_object_new (ST_TYPE_LABEL,
                              "x-expand", TRUE,
                              "y-expand", TRUE,
                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (priv->label));

  priv->subtitle = g_object_new (ST_TYPE_LABEL,
                                 "style-class", "device-subtitle",
                                 "y-expand", TRUE,
                                 "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                 NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (priv->subtitle));

  g_object_bind_property (self, "icon-name", priv->icon, "icon-name", G_BINDING_DEFAULT);
  g_object_bind_property (self, "radio-mode", priv->icon, "visible",
                          G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN);

  g_signal_connect (self, "notify::radio-mode", G_CALLBACK (net_menu_item_sync), NULL);
  g_signal_connect (self, "notify::name", G_CALLBACK (net_menu_item_sync), NULL);
}

void
net_connection_item_setup (ShellNetConnectionItem   *self,
                           gpointer                 owner,
                           ActivateConnectionFunc   activate_connection,
                           DeactivateConnectionFunc deactivate_connection,
                           NMConnection             *connection)
{
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (self);

  priv->owner = owner;
  priv->activate_connection = activate_connection;
  priv->deactivate_connection = deactivate_connection;
  priv->connection = g_object_ref (connection);

  net_menu_item_sync (NET_MENU_ITEM (self));
}

/* The connection object may differ if NetworkManager restarted and picked
 * up connections in a different order */
void
net_connection_item_update_for_connection (ShellNetConnectionItem *self,
                                           NMConnection           *connection)
{
  ShellNetConnectionItemPrivate *priv = net_connection_item_get_instance_private (self);

  g_set_object (&priv->connection, connection);
  net_menu_item_notify_name (NET_MENU_ITEM (self));
  net_menu_item_sync (NET_MENU_ITEM (self));
}

/* NetDeviceConnectionItem: a connection of a device; stands for the device
 * when it is the only one */

struct _ShellNetDeviceConnectionItem
{
  ShellNetConnectionItem parent_instance;

  char *device_name;
};

G_DEFINE_FINAL_TYPE (ShellNetDeviceConnectionItem, net_device_connection_item, NET_TYPE_CONNECTION_ITEM)

enum
{
  DCI_PROP_0,
  DCI_PROP_DEVICE_NAME,
};

static char *
net_device_connection_item_get_name (ShellNetMenuItem *item)
{
  ShellNetDeviceConnectionItem *self = NET_DEVICE_CONNECTION_ITEM (item);

  if (net_menu_item_get_radio_mode (item))
    return NET_MENU_ITEM_CLASS (net_device_connection_item_parent_class)->get_name (item);

  return g_strdup (self->device_name);
}

static void
net_device_connection_item_set_property (GObject      *object,
                                         guint         prop_id,
                                         const GValue *value,
                                         GParamSpec   *pspec)
{
  ShellNetDeviceConnectionItem *self = NET_DEVICE_CONNECTION_ITEM (object);

  switch (prop_id)
    {
    case DCI_PROP_DEVICE_NAME:
      if (g_set_str (&self->device_name, g_value_get_string (value)))
        {
          g_object_notify_by_pspec (object, pspec);
          net_menu_item_notify_name (NET_MENU_ITEM (self));
        }
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_device_connection_item_get_property (GObject    *object,
                                         guint       prop_id,
                                         GValue     *value,
                                         GParamSpec *pspec)
{
  switch (prop_id)
    {
    case DCI_PROP_DEVICE_NAME:
      g_value_set_string (value, NET_DEVICE_CONNECTION_ITEM (object)->device_name);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_device_connection_item_finalize (GObject *object)
{
  g_free (NET_DEVICE_CONNECTION_ITEM (object)->device_name);

  G_OBJECT_CLASS (net_device_connection_item_parent_class)->finalize (object);
}

static void
net_device_connection_item_class_init (ShellNetDeviceConnectionItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = net_device_connection_item_finalize;
  object_class->set_property = net_device_connection_item_set_property;
  object_class->get_property = net_device_connection_item_get_property;

  NET_MENU_ITEM_CLASS (klass)->get_name = net_device_connection_item_get_name;

  g_object_class_install_property (object_class, DCI_PROP_DEVICE_NAME,
    g_param_spec_string ("device-name", NULL, NULL, "",
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
}

static void
net_device_connection_item_init (ShellNetDeviceConnectionItem *self)
{
  self->device_name = g_strdup ("");
  g_signal_connect (self, "notify::radio-mode", G_CALLBACK (net_menu_item_notify_name), NULL);
}

/* NetVpnConnectionItem: a VPN connection with a switch */

struct _ShellNetVpnConnectionItem
{
  ShellNetConnectionItem parent_instance;

  ShellSwitch *toggle_switch;
};

G_DEFINE_FINAL_TYPE (ShellNetVpnConnectionItem, net_vpn_connection_item, NET_TYPE_CONNECTION_ITEM)

enum
{
  VPN_ITEM_ACTIVATION_FAILED,
  VPN_ITEM_N_SIGNALS
};

static guint vpn_item_signals[VPN_ITEM_N_SIGNALS];

static void
net_vpn_connection_item_sync (ShellNetMenuItem *item)
{
  if (net_menu_item_get_is_active (item))
    clutter_actor_add_accessible_state (CLUTTER_ACTOR (item), ATK_STATE_CHECKED);
  else
    clutter_actor_remove_accessible_state (CLUTTER_ACTOR (item), ATK_STATE_CHECKED);
}

static void
net_vpn_connection_item_state_changed (ShellNetMenuItem *item)
{
  NMActiveConnection *active_connection = net_menu_item_get_active_connection (item);

  if (active_connection)
    {
      NMActiveConnectionState state = nm_active_connection_get_state (active_connection);
      NMActiveConnectionStateReason reason = nm_active_connection_get_state_reason (active_connection);

      if (state == NM_ACTIVE_CONNECTION_STATE_DEACTIVATED &&
          reason != NM_ACTIVE_CONNECTION_STATE_REASON_NO_SECRETS &&
          reason != NM_ACTIVE_CONNECTION_STATE_REASON_USER_DISCONNECTED)
        g_signal_emit (item, vpn_item_signals[VPN_ITEM_ACTIVATION_FAILED], 0);
    }

  NET_MENU_ITEM_CLASS (net_vpn_connection_item_parent_class)->active_connection_state_changed (item);
}

static char *
net_vpn_connection_item_get_icon_name (ShellNetMenuItem *item)
{
  switch (net_menu_item_get_state (item))
    {
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATING:
      return g_strdup ("network-vpn-acquiring-symbolic");
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATED:
      return g_strdup ("network-vpn-symbolic");
    default:
      return g_strdup ("network-vpn-disabled-symbolic");
    }
}

static void
on_vpn_switch_state (ShellNetVpnConnectionItem *self)
{
  /* The switch handle is reactive, so events don't reach the item;
   * activate it by hand */
  if (net_menu_item_get_is_active (NET_MENU_ITEM (self)) ==
      shell_switch_get_state (self->toggle_switch))
    return;

  shell_popup_base_menu_item_activate (SHELL_POPUP_BASE_MENU_ITEM (self), NULL);
}

static void
net_vpn_connection_item_class_init (ShellNetVpnConnectionItemClass *klass)
{
  ShellNetMenuItemClass *item_class = NET_MENU_ITEM_CLASS (klass);

  item_class->sync = net_vpn_connection_item_sync;
  item_class->active_connection_state_changed = net_vpn_connection_item_state_changed;
  item_class->get_icon_name = net_vpn_connection_item_get_icon_name;

  vpn_item_signals[VPN_ITEM_ACTIVATION_FAILED] =
    g_signal_new ("activation-failed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
net_vpn_connection_item_init (ShellNetVpnConnectionItem *self)
{
  ShellNetConnectionItemPrivate *priv =
    net_connection_item_get_instance_private (NET_CONNECTION_ITEM (self));

  clutter_actor_set_x_expand (CLUTTER_ACTOR (priv->label), TRUE);
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_CHECK_MENU_ITEM);
  clutter_actor_hide (CLUTTER_ACTOR (priv->icon));
  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (priv->label));

  self->toggle_switch = shell_switch_new (FALSE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->toggle_switch));

  g_object_bind_property (self, "is-active", self->toggle_switch, "state",
                          G_BINDING_SYNC_CREATE);
  g_signal_connect_swapped (self->toggle_switch, "notify::state",
                            G_CALLBACK (on_vpn_switch_state), self);

  g_object_bind_property (self, "name", priv->label, "text", G_BINDING_SYNC_CREATE);
}

/* NetDeviceItem: a device with its connections */

typedef struct
{
  NMClient *client;
  NMDevice *device;
  char *device_name;
  gboolean single_device_mode;

  GHashTable *connection_items; /* NMConnection → NetDeviceConnectionItem */
  NetItemSorter sorter;

  ShellPopupImageMenuItem *auto_connect_item;
  ShellPopupMenuItem *deactivate_item;
} ShellNetDeviceItemPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNetDeviceItem, net_device_item, NET_TYPE_SECTION_ITEM)

enum
{
  DEV_PROP_0,
  DEV_PROP_SINGLE_DEVICE_MODE,
};

static NMDevice *
net_device_item_get_device (ShellNetDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);

  return priv->device;
}

static void
net_device_item_set_single_device_mode (ShellNetDeviceItem *self,
                                        gboolean           single)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);

  if (priv->single_device_mode == !!single)
    return;

  priv->single_device_mode = !!single;
  g_object_notify (G_OBJECT (self), "single-device-mode");
  net_menu_item_sync (NET_MENU_ITEM (self));
}

void
net_device_item_set_device_name (ShellNetDeviceItem *self,
                                 const char         *name)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);

  g_set_str (&priv->device_name, name);
  net_menu_item_notify_name (NET_MENU_ITEM (self));
}

static char *
net_device_item_get_name (ShellNetMenuItem *item)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (item));

  return g_strdup (priv->device_name);
}

static gint64
net_device_item_get_timestamp (ShellNetMenuItem *item)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (item));
  gpointer first = priv->sorter.mru ? net_item_sorter_first_mru (&priv->sorter) : NULL;

  return first ? net_item_get_timestamp (first) : 0;
}

static void
net_device_item_sync (ShellNetMenuItem *item)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (item));
  guint n_items;
  gboolean radio;

  if (!priv->connection_items)
    return;

  n_items = g_hash_table_size (priv->connection_items);
  net_menu_item_set_radio_mode (item, n_items > 1);
  radio = net_menu_item_get_radio_mode (item);
  net_section_item_set_use_submenu (NET_SECTION_ITEM (item), radio && !priv->single_device_mode);
  shell_actor_set_visible (CLUTTER_ACTOR (priv->auto_connect_item), n_items == 0);
  shell_actor_set_visible (CLUTTER_ACTOR (priv->deactivate_item),
                             radio && net_menu_item_get_is_active (item));
}

static void
net_device_item_real_auto_connect (ShellNetDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  g_autoptr (NMConnection) connection = nm_simple_connection_new ();

  nm_client_add_and_activate_connection_async (priv->client, connection, priv->device,
                                               NULL, NULL, NULL, NULL);
}

static void
on_auto_connect (ClutterEvent *event,
                 gpointer      user_data)
{
  ShellNetDeviceItem *self = user_data;

  NET_DEVICE_ITEM_GET_CLASS (self)->auto_connect (self);
}

static void
net_device_item_activate_connection (gpointer      owner,
                                     NMConnection *connection)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (owner));

  nm_client_activate_connection_async (priv->client, connection, priv->device,
                                       NULL, NULL, NULL, NULL);
}

static void
net_device_item_deactivate_connection (gpointer            owner,
                                       NMActiveConnection *active_connection)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (owner));

  nm_device_disconnect_async (priv->device, NULL, NULL, NULL);
}

static void
on_deactivate (ClutterEvent *event,
               gpointer      user_data)
{
  net_device_item_deactivate_connection (user_data, NULL);
}

static ShellPopupBaseMenuItem *
net_device_item_get_activatable_item (ShellNetDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  gpointer last_used = net_item_sorter_first_mru (&priv->sorter);
  gpointer first;

  if (last_used && net_item_get_timestamp (last_used) > 0)
    return last_used;

  first = net_item_sorter_first (&priv->sorter);
  if (first)
    return first;

  return SHELL_POPUP_BASE_MENU_ITEM (priv->auto_connect_item);
}

static void
net_device_item_activate (ShellPopupBaseMenuItem *item,
                          ClutterEvent           *event)
{
  ShellNetDeviceItem *self = NET_DEVICE_ITEM (item);
  ShellPopupBaseMenuItem *activatable;

  SHELL_POPUP_BASE_MENU_ITEM_CLASS (net_device_item_parent_class)->activate (item, event);

  if (net_menu_item_get_active_connection (NET_MENU_ITEM (self)))
    {
      net_device_item_deactivate_connection (self, NULL);
      return;
    }

  activatable = net_device_item_get_activatable_item (self);
  if (activatable)
    shell_popup_base_menu_item_activate (activatable, NULL);
}

static void
net_device_item_active_connection_changed (ShellNetDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  NMActiveConnection *old_active = net_menu_item_get_active_connection (NET_MENU_ITEM (self));
  NMActiveConnection *new_active;
  ShellNetMenuItem *item;

  if (old_active)
    {
      item = g_hash_table_lookup (priv->connection_items,
                                  nm_active_connection_get_connection (old_active));
      if (item)
        net_menu_item_set_active_connection (item, NULL);
    }

  new_active = nm_device_get_active_connection (priv->device);
  net_menu_item_set_active_connection (NET_MENU_ITEM (self), new_active);

  if (new_active)
    {
      item = g_hash_table_lookup (priv->connection_items,
                                  nm_active_connection_get_connection (new_active));
      if (item)
        net_menu_item_set_active_connection (item, new_active);
    }
}

static void
on_connection_changed (NMConnection       *connection,
                       ShellNetDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  ShellNetConnectionItem *item = g_hash_table_lookup (priv->connection_items, connection);

  if (item)
    net_connection_item_update_for_connection (item, connection);
}

static void
net_device_item_resort_item (ShellNetDeviceItem *self,
                             GObject            *item)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  guint pos = net_item_sorter_upsert (&priv->sorter, item);

  shell_popup_menu_base_move_menu_item (net_section_item_get_section (NET_SECTION_ITEM (self)),
                                        item, pos);
}

static void
on_connection_item_name (GObject            *item,
                         GParamSpec         *pspec,
                         ShellNetDeviceItem *self)
{
  net_device_item_resort_item (self, item);
}

static void
net_device_item_add_connection (ShellNetDeviceItem *self,
                                NMConnection       *connection)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  ShellNetDeviceConnectionItem *item;
  guint pos;

  if (g_hash_table_contains (priv->connection_items, connection))
    return;

  g_signal_connect_object (connection, "changed", G_CALLBACK (on_connection_changed), self, 0);

  item = g_object_new (NET_TYPE_DEVICE_CONNECTION_ITEM, NULL);
  net_connection_item_setup (NET_CONNECTION_ITEM (item), self,
                             net_device_item_activate_connection,
                             net_device_item_deactivate_connection,
                             connection);

  g_object_bind_property (self, "radio-mode", item, "radio-mode", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self, "name", item, "device-name", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self, "icon-name", item, "icon-name", G_BINDING_SYNC_CREATE);
  g_signal_connect_object (item, "notify::name", G_CALLBACK (on_connection_item_name), self, 0);

  pos = net_item_sorter_upsert (&priv->sorter, item);
  shell_popup_menu_base_add_menu_item (net_section_item_get_section (NET_SECTION_ITEM (self)),
                                       G_OBJECT (item), pos);
  g_hash_table_insert (priv->connection_items, g_object_ref (connection), item);
  net_menu_item_sync (NET_MENU_ITEM (self));
}

static void
net_device_item_remove_connection (ShellNetDeviceItem *self,
                                   NMConnection       *connection)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  ClutterActor *item = g_hash_table_lookup (priv->connection_items, connection);

  if (!item)
    return;

  g_signal_handlers_disconnect_by_func (connection, on_connection_changed, self);
  net_item_sorter_delete (&priv->sorter, item);
  g_hash_table_remove (priv->connection_items, connection);
  clutter_actor_destroy (item);

  net_menu_item_sync (NET_MENU_ITEM (self));
}

static void
net_device_item_sync_connections (ShellNetDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  const GPtrArray *connections = nm_device_get_available_connections (priv->device);
  g_autoptr (GPtrArray) available = g_ptr_array_new ();
  g_autoptr (GPtrArray) removed = g_ptr_array_new_with_free_func (g_object_unref);
  GHashTableIter iter;
  gpointer key;
  guint i;

  for (i = 0; connections && i < connections->len; i++)
    {
      if (nm_connection_get_id (connections->pdata[i]))
        g_ptr_array_add (available, connections->pdata[i]);
    }

  g_hash_table_iter_init (&iter, priv->connection_items);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      if (!g_ptr_array_find (available, key, NULL))
        g_ptr_array_add (removed, g_object_ref (key));
    }

  for (i = 0; i < removed->len; i++)
    net_device_item_remove_connection (self, removed->pdata[i]);

  for (i = 0; i < available->len; i++)
    net_device_item_add_connection (self, available->pdata[i]);
}

void
net_device_item_setup (ShellNetDeviceItem *self,
                       NMClient           *client,
                       NMDevice           *device)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);
  ShellPopupMenuBase *section = net_section_item_get_section (NET_SECTION_ITEM (self));

  priv->client = g_object_ref (client);
  priv->device = g_object_ref (device);

  /* Shown when there are no connections */
  priv->auto_connect_item =
    shell_popup_menu_base_add_image_action (section, _("Connect"), "", on_auto_connect, self, NULL);

  /* Stands for the device as a whole when shown */
  g_object_bind_property (self, "name",
                          shell_popup_image_menu_item_get_label (priv->auto_connect_item), "text",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (self, "icon-name",
                          shell_popup_image_menu_item_get_icon (priv->auto_connect_item), "icon-name",
                          G_BINDING_SYNC_CREATE);

  priv->deactivate_item =
    shell_popup_menu_base_add_action (section, _("Turn Off"), on_deactivate, self, NULL);

  g_signal_connect_object (client, "notify::connectivity",
                           G_CALLBACK (net_menu_item_notify_icon_name), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (client, "notify::primary-connection",
                           G_CALLBACK (net_menu_item_notify_icon_name), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (device, "notify::available-connections",
                           G_CALLBACK (net_device_item_sync_connections), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (device, "notify::active-connection",
                           G_CALLBACK (net_device_item_active_connection_changed), self,
                           G_CONNECT_SWAPPED);

  net_device_item_sync_connections (self);
  net_device_item_active_connection_changed (self);
}

static void
net_device_item_dispose (GObject *object)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (object));

  if (priv->connection_items)
    {
      GHashTableIter iter;
      gpointer key;

      g_hash_table_iter_init (&iter, priv->connection_items);
      while (g_hash_table_iter_next (&iter, &key, NULL))
        g_signal_handlers_disconnect_by_func (key, on_connection_changed, object);
    }
  /* The NMClient's last unref, wherever it happens, resets every NMObject's
   * object-path and array properties and emits their notifies
   * (notify::available-connections at shutdown): with the handlers still
   * connected they would run on this half-disposed item. */
  if (priv->device)
    g_signal_handlers_disconnect_by_data (priv->device, object);
  if (priv->client)
    g_signal_handlers_disconnect_by_data (priv->client, object);
  g_clear_pointer (&priv->connection_items, g_hash_table_unref);
  net_item_sorter_clear (&priv->sorter);
  g_clear_object (&priv->client);
  g_clear_object (&priv->device);

  G_OBJECT_CLASS (net_device_item_parent_class)->dispose (object);
}

static void
net_device_item_finalize (GObject *object)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (object));

  g_free (priv->device_name);

  G_OBJECT_CLASS (net_device_item_parent_class)->finalize (object);
}

static void
net_device_item_set_property (GObject      *object,
                              guint         prop_id,
                              const GValue *value,
                              GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case DEV_PROP_SINGLE_DEVICE_MODE:
      net_device_item_set_single_device_mode (NET_DEVICE_ITEM (object), g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_device_item_get_property (GObject    *object,
                              guint       prop_id,
                              GValue     *value,
                              GParamSpec *pspec)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (object));

  switch (prop_id)
    {
    case DEV_PROP_SINGLE_DEVICE_MODE:
      g_value_set_boolean (value, priv->single_device_mode);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_device_item_class_init (ShellNetDeviceItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellNetMenuItemClass *item_class = NET_MENU_ITEM_CLASS (klass);

  object_class->dispose = net_device_item_dispose;
  object_class->finalize = net_device_item_finalize;
  object_class->set_property = net_device_item_set_property;
  object_class->get_property = net_device_item_get_property;

  SHELL_POPUP_BASE_MENU_ITEM_CLASS (klass)->activate = net_device_item_activate;

  item_class->get_name = net_device_item_get_name;
  item_class->get_timestamp = net_device_item_get_timestamp;
  item_class->sync = net_device_item_sync;

  klass->auto_connect = net_device_item_real_auto_connect;

  g_object_class_install_property (object_class, DEV_PROP_SINGLE_DEVICE_MODE,
    g_param_spec_boolean ("single-device-mode", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
}

static void
net_device_item_init (ShellNetDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (self);

  priv->device_name = g_strdup ("");
  priv->connection_items = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
  net_item_sorter_init (&priv->sorter, net_sort_by_name, TRUE);
}

/* Wired */

struct _ShellNetWiredDeviceItem
{
  ShellNetDeviceItem parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellNetWiredDeviceItem, net_wired_device_item, NET_TYPE_DEVICE_ITEM)

static char *
net_wired_device_item_get_icon_name (ShellNetMenuItem *item)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (item));

  switch (net_menu_item_get_state (item))
    {
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATING:
      return g_strdup ("network-wired-acquiring-symbolic");
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATED:
      return g_strdup (net_can_reach_internet (priv->client, priv->device)
                       ? "network-wired-symbolic"
                       : "network-wired-no-route-symbolic");
    default:
      return g_strdup ("network-wired-disconnected-symbolic");
    }
}

static void
net_wired_device_item_sync (ShellNetMenuItem *item)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (item));
  gboolean has_carrier = TRUE;

  if (priv->device && NM_IS_DEVICE_ETHERNET (priv->device))
    has_carrier = nm_device_ethernet_get_carrier (NM_DEVICE_ETHERNET (priv->device));

  shell_actor_set_visible (CLUTTER_ACTOR (item), has_carrier);

  NET_MENU_ITEM_CLASS (net_wired_device_item_parent_class)->sync (item);
}

static void
net_wired_device_item_class_init (ShellNetWiredDeviceItemClass *klass)
{
  ShellNetMenuItemClass *item_class = NET_MENU_ITEM_CLASS (klass);

  item_class->get_icon_name = net_wired_device_item_get_icon_name;
  item_class->sync = net_wired_device_item_sync;
}

static void
net_wired_device_item_init (ShellNetWiredDeviceItem *self)
{
}

/* Mobile broadband */

struct _ShellNetModemDeviceItem
{
  ShellNetDeviceItem parent_instance;

  ShellModem *modem;
};

G_DEFINE_FINAL_TYPE (ShellNetModemDeviceItem, net_modem_device_item, NET_TYPE_DEVICE_ITEM)

static char *
net_modem_device_item_get_icon_name (ShellNetMenuItem *item)
{
  ShellNetModemDeviceItem *self = NET_MODEM_DEVICE_ITEM (item);

  switch (net_menu_item_get_state (item))
    {
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATING:
      return g_strdup ("network-cellular-acquiring-symbolic");
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATED:
      return g_strdup_printf ("network-cellular-signal-%s-symbolic",
                              net_signal_to_icon (self->modem ? shell_modem_get_signal_quality (self->modem) : 0));
    default:
      return g_strdup (net_menu_item_get_active_connection (item)
                       ? "network-cellular-signal-none-symbolic"
                       : "network-cellular-disabled-symbolic");
    }
}

static char *
net_modem_device_item_get_name (ShellNetMenuItem *item)
{
  ShellNetModemDeviceItem *self = NET_MODEM_DEVICE_ITEM (item);
  const char *operator_name = self->modem ? shell_modem_get_operator_name (self->modem) : NULL;

  if (operator_name && *operator_name)
    return g_strdup (operator_name);

  return NET_MENU_ITEM_CLASS (net_modem_device_item_parent_class)->get_name (item);
}

gboolean
net_modem_device_item_get_wwan_panel_supported (ShellNetModemDeviceItem *self)
{
  NMDevice *device = net_device_item_get_device (NET_DEVICE_ITEM (self));

  /* The wwan panel doesn't support CDMA_EVDO modems */
  return (nm_device_modem_get_current_capabilities (NM_DEVICE_MODEM (device)) &
          (NM_DEVICE_MODEM_CAPABILITY_GSM_UMTS | NM_DEVICE_MODEM_CAPABILITY_LTE)) != 0;
}

static void
net_modem_device_item_auto_connect (ShellNetDeviceItem *item)
{
  NMDevice *device = net_device_item_get_device (item);

  if (net_modem_device_item_get_wwan_panel_supported (NET_MODEM_DEVICE_ITEM (item)))
    shell_util_launch_settings_panel ("wwan", "show-device", nm_device_get_udi (device), NULL);
  else
    shell_util_launch_settings_panel ("network", "connect-3g", nm_device_get_path (device), NULL);
}

static void
net_modem_device_item_session_updated (ShellNetModemDeviceItem *self)
{
  ShellNetDeviceItemPrivate *priv = net_device_item_get_instance_private (NET_DEVICE_ITEM (self));

  shell_popup_base_menu_item_set_sensitive (SHELL_POPUP_BASE_MENU_ITEM (priv->auto_connect_item),
                                            shell_session_mode_get_has_windows (shell_session_mode_get_default ()));
}

static void
on_operator_name (ShellNetModemDeviceItem *self)
{
  net_menu_item_notify_name (NET_MENU_ITEM (self));
  net_menu_item_sync (NET_MENU_ITEM (self));
}

static void
net_modem_device_item_dispose (GObject *object)
{
  ShellNetModemDeviceItem *self = NET_MODEM_DEVICE_ITEM (object);

  if (self->modem)
    g_signal_handlers_disconnect_by_data (self->modem, self);
  g_clear_object (&self->modem);

  G_OBJECT_CLASS (net_modem_device_item_parent_class)->dispose (object);
}

static void
net_modem_device_item_class_init (ShellNetModemDeviceItemClass *klass)
{
  ShellNetMenuItemClass *item_class = NET_MENU_ITEM_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = net_modem_device_item_dispose;

  item_class->get_icon_name = net_modem_device_item_get_icon_name;
  item_class->get_name = net_modem_device_item_get_name;
  NET_DEVICE_ITEM_CLASS (klass)->auto_connect = net_modem_device_item_auto_connect;
}

static void
net_modem_device_item_init (ShellNetModemDeviceItem *self)
{
}

void
net_modem_device_item_setup (ShellNetModemDeviceItem *self)
{
  NMDevice *device = net_device_item_get_device (NET_DEVICE_ITEM (self));

  self->modem = shell_modem_new_for_device (NM_DEVICE_MODEM (device));
  if (self->modem)
    {
      g_signal_connect_object (self->modem, "notify::operator-name",
                               G_CALLBACK (on_operator_name), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->modem, "notify::signal-quality",
                               G_CALLBACK (net_menu_item_notify_icon_name), self, G_CONNECT_SWAPPED);
    }

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (net_modem_device_item_session_updated), self,
                           G_CONNECT_SWAPPED);
  net_modem_device_item_session_updated (self);
}

/* Bluetooth tethering */

struct _ShellNetBtDeviceItem
{
  ShellNetDeviceItem parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellNetBtDeviceItem, net_bt_device_item, NET_TYPE_DEVICE_ITEM)

static char *
net_bt_device_item_get_icon_name (ShellNetMenuItem *item)
{
  switch (net_menu_item_get_state (item))
    {
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATING:
      return g_strdup ("network-cellular-acquiring-symbolic");
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATED:
      return g_strdup ("network-cellular-connected-symbolic");
    default:
      return g_strdup (net_menu_item_get_active_connection (item)
                       ? "network-cellular-signal-none-symbolic"
                       : "network-cellular-disabled-symbolic");
    }
}

static char *
net_bt_device_item_get_name (ShellNetMenuItem *item)
{
  NMDevice *device = net_device_item_get_device (NET_DEVICE_ITEM (item));

  return device ? g_strdup (nm_device_bt_get_name (NM_DEVICE_BT (device))) : NULL;
}

static void
net_bt_device_item_class_init (ShellNetBtDeviceItemClass *klass)
{
  ShellNetMenuItemClass *item_class = NET_MENU_ITEM_CLASS (klass);

  item_class->get_icon_name = net_bt_device_item_get_icon_name;
  item_class->get_name = net_bt_device_item_get_name;
}

static void
net_bt_device_item_init (ShellNetBtDeviceItem *self)
{
}

/* WirelessNetwork: access points sharing an SSID, mode and security */

struct _ShellNetWirelessNetwork
{
  GObject parent_instance;

  NMDeviceWifi *device;
  GPtrArray *access_points; /* in the order they were added */
  GPtrArray *connections;
  char *name;
  GBytes *ssid;
  NMAccessPoint *best_ap;
  NM80211Mode mode;
  NMUtilsSecurityType security_type;
};

G_DEFINE_FINAL_TYPE (ShellNetWirelessNetwork, net_wireless_network, G_TYPE_OBJECT)

enum
{
  NETWORK_PROP_0,
  NETWORK_PROP_NAME,
  NETWORK_PROP_ICON_NAME,
  NETWORK_PROP_SECURE,
  NETWORK_PROP_IS_ACTIVE,
  NETWORK_PROP_SIGNAL_STRENGTH,
  NETWORK_N_PROPS
};

static GParamSpec *network_props[NETWORK_N_PROPS];

enum
{
  NETWORK_DESTROY,
  NETWORK_N_SIGNALS
};

static guint network_signals[NETWORK_N_SIGNALS];

static guint
net_wireless_network_get_signal_strength (ShellNetWirelessNetwork *self)
{
  return self->best_ap ? nm_access_point_get_strength (self->best_ap) : 0;
}

static char *
net_wireless_network_get_icon_name (ShellNetWirelessNetwork *self)
{
  if (self->mode == NM_802_11_MODE_ADHOC)
    return g_strdup ("network-workgroup-symbolic");

  if (!self->best_ap)
    return g_strdup ("");

  return g_strdup_printf ("network-wireless-signal-%s-symbolic",
                          net_signal_to_icon (nm_access_point_get_strength (self->best_ap)));
}

static gboolean
net_wireless_network_get_secure (ShellNetWirelessNetwork *self)
{
  return self->security_type != NMU_SEC_NONE &&
         self->security_type != NMU_SEC_OWE;
}

static gboolean
net_wireless_network_get_is_active (ShellNetWirelessNetwork *self)
{
  NMActiveConnection *active_connection;
  NMAccessPoint *active_ap = nm_device_wifi_get_active_access_point (self->device);

  if (active_ap && g_ptr_array_find (self->access_points, active_ap, NULL))
    return TRUE;

  active_connection = nm_device_get_active_connection (NM_DEVICE (self->device));
  if (active_connection)
    return g_ptr_array_find (self->connections,
                             nm_active_connection_get_connection (active_connection), NULL);

  return FALSE;
}

static gboolean
net_wireless_network_has_access_points (ShellNetWirelessNetwork *self)
{
  return self->access_points->len > 0;
}

static gboolean
net_wireless_network_has_connections (ShellNetWirelessNetwork *self)
{
  return self->connections->len > 0;
}

static gboolean
net_wireless_network_can_autoconnect (ShellNetWirelessNetwork *self)
{
  return self->security_type != NMU_SEC_WPA_ENTERPRISE &&
         self->security_type != NMU_SEC_WPA2_ENTERPRISE;
}

static NMUtilsSecurityType
net_wireless_network_get_ap_security_type (ShellNetWirelessNetwork *self,
                                           NMAccessPoint           *ap)
{
  static GArray *types = NULL;
  NMDeviceWifiCapabilities caps = nm_device_wifi_get_capabilities (self->device);
  gboolean ad_hoc = nm_access_point_get_mode (ap) == NM_802_11_MODE_ADHOC;
  guint i;

  /* Every security type, best first */
  if (!types)
    {
      GEnumClass *enum_class = g_type_class_ref (NM_TYPE_UTILS_SECURITY_TYPE);

      types = g_array_new (FALSE, FALSE, sizeof (int));
      for (i = 0; i < enum_class->n_values; i++)
        {
          int value = enum_class->values[i].value;
          guint j = 0;

          while (j < types->len && g_array_index (types, int, j) > value)
            j++;
          g_array_insert_val (types, j, value);
        }
      g_type_class_unref (enum_class);
    }

  for (i = 0; i < types->len; i++)
    {
      NMUtilsSecurityType type = g_array_index (types, int, i);

      if (nm_utils_security_valid (type, caps, TRUE, ad_hoc,
                                   nm_access_point_get_flags (ap),
                                   nm_access_point_get_wpa_flags (ap),
                                   nm_access_point_get_rsn_flags (ap)))
        return type;
    }

  return NMU_SEC_INVALID;
}

static void
net_wireless_network_update_best_ap (ShellNetWirelessNetwork *self)
{
  NMAccessPoint *best = NULL;
  guint i;

  for (i = 0; i < self->access_points->len; i++)
    {
      NMAccessPoint *ap = self->access_points->pdata[i];

      if (!best || nm_access_point_get_strength (ap) > nm_access_point_get_strength (best))
        best = ap;
    }

  if (self->best_ap == best)
    return;

  self->best_ap = best;
  g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_ICON_NAME]);
}

static gboolean
net_wireless_network_check_access_point (ShellNetWirelessNetwork *self,
                                         NMAccessPoint           *ap)
{
  NMUtilsSecurityType security_type;
  GBytes *ssid = nm_access_point_get_ssid (ap);

  if (!ssid)
    return FALSE;

  security_type = net_wireless_network_get_ap_security_type (self, ap);
  if (security_type == NMU_SEC_INVALID)
    return FALSE;

  if (self->access_points->len == 0)
    return TRUE;

  return g_bytes_equal (self->ssid, ssid) &&
         self->mode == nm_access_point_get_mode (ap) &&
         self->security_type == security_type;
}

static void
on_ap_strength (ShellNetWirelessNetwork *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_ICON_NAME]);
  g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_SIGNAL_STRENGTH]);
  net_wireless_network_update_best_ap (self);
}

static gboolean
net_wireless_network_add_access_point (ShellNetWirelessNetwork *self,
                                       NMAccessPoint           *ap)
{
  gboolean was_active;

  if (!net_wireless_network_check_access_point (self, ap))
    return FALSE;

  if (self->access_points->len == 0)
    {
      g_autofree char *name = NULL;
      gsize len;
      const guint8 *data;

      g_clear_pointer (&self->ssid, g_bytes_unref);
      self->ssid = g_bytes_ref (nm_access_point_get_ssid (ap));
      self->mode = nm_access_point_get_mode (ap);
      self->security_type = net_wireless_network_get_ap_security_type (self, ap);

      data = g_bytes_get_data (self->ssid, &len);
      name = nm_utils_ssid_to_utf8 (data, len);
      g_free (self->name);
      self->name = g_strdup (name && *name ? name : "<unknown>");

      g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_NAME]);
      g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_SECURE]);
    }

  was_active = net_wireless_network_get_is_active (self);
  if (!g_ptr_array_find (self->access_points, ap, NULL))
    {
      g_ptr_array_add (self->access_points, g_object_ref (ap));
      g_signal_connect_object (ap, "notify::strength",
                               G_CALLBACK (on_ap_strength), self, G_CONNECT_SWAPPED);
    }
  net_wireless_network_update_best_ap (self);

  if (was_active != net_wireless_network_get_is_active (self))
    g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_IS_ACTIVE]);

  return TRUE;
}

static gboolean
net_wireless_network_remove_access_point (ShellNetWirelessNetwork *self,
                                          NMAccessPoint           *ap)
{
  gboolean was_active = net_wireless_network_get_is_active (self);
  guint index;

  if (!g_ptr_array_find (self->access_points, ap, &index))
    return FALSE;

  g_signal_handlers_disconnect_by_data (ap, self);
  g_ptr_array_remove_index (self->access_points, index);
  net_wireless_network_update_best_ap (self);

  if (was_active != net_wireless_network_get_is_active (self))
    g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_IS_ACTIVE]);

  return TRUE;
}

static int
net_wireless_network_compare (ShellNetWirelessNetwork *self,
                              ShellNetWirelessNetwork *other)
{
  int cmp;

  /* known connections first */
  cmp = net_wireless_network_has_connections (other) - net_wireless_network_has_connections (self);
  if (cmp != 0)
    return cmp;

  cmp = net_wireless_network_has_access_points (other) - net_wireless_network_has_access_points (self);
  if (cmp != 0)
    return cmp;

  /* stronger first */
  cmp = (int) net_wireless_network_get_signal_strength (other) -
        (int) net_wireless_network_get_signal_strength (self);
  if (cmp != 0)
    return cmp;

  /* secure first */
  cmp = net_wireless_network_get_secure (other) - net_wireless_network_get_secure (self);
  if (cmp != 0)
    return cmp;

  return g_utf8_collate (self->name, other->name);
}

static void
net_wireless_network_check_connections (ShellNetWirelessNetwork *self,
                                        const GPtrArray         *connections)
{
  guint i, j;

  g_ptr_array_set_size (self->connections, 0);
  for (i = 0; connections && i < connections->len; i++)
    {
      for (j = 0; j < self->access_points->len; j++)
        {
          if (nm_access_point_connection_valid (self->access_points->pdata[j],
                                                connections->pdata[i]))
            {
              g_ptr_array_add (self->connections, g_object_ref (connections->pdata[i]));
              break;
            }
        }
    }
}

static void
net_wireless_network_activate (ShellNetWirelessNetwork *self)
{
  NMClient *client = nm_object_get_client (NM_OBJECT (self->device));
  NMAccessPoint *ap = self->access_points->len > 0 ? self->access_points->pdata[0] : NULL;
  NMConnection *conn = self->connections->len > 0 ? self->connections->pdata[0] : NULL;

  if (conn)
    {
      nm_client_activate_connection_async (client, conn, NM_DEVICE (self->device),
                                           NULL, NULL, NULL, NULL);
    }
  else if (!net_wireless_network_can_autoconnect (self))
    {
      shell_util_launch_settings_panel ("wifi", "connect-8021x-wifi",
                                 nm_object_get_path (NM_OBJECT (self->device)),
                                 ap ? nm_object_get_path (NM_OBJECT (ap)) : "",
                                 NULL);
    }
  else
    {
      g_autoptr (NMConnection) connection = nm_simple_connection_new ();
      g_autoptr (GPermission) permission = NULL;
      gboolean allowed_to_share = FALSE;

      permission = polkit_permission_new_sync ("org.freedesktop.NetworkManager.settings.modify.system",
                                               NULL, NULL, NULL);
      if (permission)
        allowed_to_share = g_permission_get_allowed (permission);

      if (!allowed_to_share)
        {
          NMSetting *setting = nm_setting_connection_new ();

          nm_setting_connection_add_permission (NM_SETTING_CONNECTION (setting), "user",
                                                g_get_user_name (), NULL);
          nm_connection_add_setting (connection, setting);
        }

      nm_client_add_and_activate_connection_async (client, connection, NM_DEVICE (self->device),
                                                   ap ? nm_object_get_path (NM_OBJECT (ap)) : NULL,
                                                   NULL, NULL, NULL);
    }
}

static void
net_wireless_network_destroy (ShellNetWirelessNetwork *self)
{
  g_object_ref (self);
  g_signal_emit (self, network_signals[NETWORK_DESTROY], 0);
  g_object_run_dispose (G_OBJECT (self));
  g_object_unref (self);
}

static void
on_network_device_active (ShellNetWirelessNetwork *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), network_props[NETWORK_PROP_IS_ACTIVE]);
}

static void
net_wireless_network_dispose (GObject *object)
{
  ShellNetWirelessNetwork *self = NET_WIRELESS_NETWORK (object);
  guint i;

  if (self->device)
    g_signal_handlers_disconnect_by_data (self->device, self);
  for (i = 0; self->access_points && i < self->access_points->len; i++)
    g_signal_handlers_disconnect_by_data (self->access_points->pdata[i], self);

  g_clear_pointer (&self->access_points, g_ptr_array_unref);
  g_clear_pointer (&self->connections, g_ptr_array_unref);
  g_clear_object (&self->device);
  self->best_ap = NULL;

  G_OBJECT_CLASS (net_wireless_network_parent_class)->dispose (object);
}

static void
net_wireless_network_finalize (GObject *object)
{
  ShellNetWirelessNetwork *self = NET_WIRELESS_NETWORK (object);

  g_free (self->name);
  g_clear_pointer (&self->ssid, g_bytes_unref);

  G_OBJECT_CLASS (net_wireless_network_parent_class)->finalize (object);
}

static void
net_wireless_network_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  ShellNetWirelessNetwork *self = NET_WIRELESS_NETWORK (object);

  switch (prop_id)
    {
    case NETWORK_PROP_NAME:
      g_value_set_string (value, self->name);
      break;
    case NETWORK_PROP_ICON_NAME:
      g_value_take_string (value, net_wireless_network_get_icon_name (self));
      break;
    case NETWORK_PROP_SECURE:
      g_value_set_boolean (value, net_wireless_network_get_secure (self));
      break;
    case NETWORK_PROP_IS_ACTIVE:
      g_value_set_boolean (value, self->device && net_wireless_network_get_is_active (self));
      break;
    case NETWORK_PROP_SIGNAL_STRENGTH:
      g_value_set_uint (value, net_wireless_network_get_signal_strength (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_wireless_network_class_init (ShellNetWirelessNetworkClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = net_wireless_network_dispose;
  object_class->finalize = net_wireless_network_finalize;
  object_class->get_property = net_wireless_network_get_property;

  network_props[NETWORK_PROP_NAME] =
    g_param_spec_string ("name", NULL, NULL, "", G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  network_props[NETWORK_PROP_ICON_NAME] =
    g_param_spec_string ("icon-name", NULL, NULL, "", G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  network_props[NETWORK_PROP_SECURE] =
    g_param_spec_boolean ("secure", NULL, NULL, FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  network_props[NETWORK_PROP_IS_ACTIVE] =
    g_param_spec_boolean ("is-active", NULL, NULL, FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  network_props[NETWORK_PROP_SIGNAL_STRENGTH] =
    g_param_spec_uint ("signal-strength", NULL, NULL, 0, G_MAXUINT, 0,
                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, NETWORK_N_PROPS, network_props);

  network_signals[NETWORK_DESTROY] =
    g_signal_new ("destroy", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
net_wireless_network_init (ShellNetWirelessNetwork *self)
{
  self->access_points = g_ptr_array_new_with_free_func (g_object_unref);
  self->connections = g_ptr_array_new_with_free_func (g_object_unref);
  self->name = g_strdup ("");
  self->security_type = NMU_SEC_NONE;
}

static ShellNetWirelessNetwork *
net_wireless_network_new (NMDeviceWifi *device)
{
  ShellNetWirelessNetwork *self = g_object_new (NET_TYPE_WIRELESS_NETWORK, NULL);

  self->device = g_object_ref (device);
  g_signal_connect_swapped (device, "notify::active-access-point",
                            G_CALLBACK (on_network_device_active), self);
  g_signal_connect_swapped (device, "notify::active-connection",
                            G_CALLBACK (on_network_device_active), self);
  return self;
}

/* A Wi-Fi network in the list */

typedef struct
{
  ShellNetWirelessNetwork *network;
  StLabel *label;
} NetworkItem;

static void
network_item_free (gpointer data)
{
  NetworkItem *item = data;

  g_clear_object (&item->network);
  g_free (item);
}

static NetworkItem *
network_item_get (gpointer menu_item)
{
  return g_object_get_data (G_OBJECT (menu_item), "shell-network-item");
}

static void
network_item_update_accessible_name (ShellPopupBaseMenuItem *menu_item)
{
  NetworkItem *item = network_item_get (menu_item);
  g_autofree char *strength = NULL;
  g_autofree char *accessible_name = NULL;

  if (!item->network->device)
    return;

  strength = g_strdup_printf (_("Signal strength %u%%"),
                              net_wireless_network_get_signal_strength (item->network));
  /* translators: The first placeholder is the network name, the second and
   * indication whether it is secure, and the last the signal strength
   * indication */
  accessible_name = g_strdup_printf (_("%s, %s, %s"),
                                     st_label_get_text (item->label),
                                     net_wireless_network_get_secure (item->network)
                                     ? _("Secure") : _("Not secure"),
                                     strength);
  clutter_actor_set_accessible_name (CLUTTER_ACTOR (menu_item), accessible_name);
}

static void
network_item_is_active_changed (ShellPopupBaseMenuItem *menu_item)
{
  NetworkItem *item = network_item_get (menu_item);

  if (item->network->device && net_wireless_network_get_is_active (item->network))
    clutter_actor_add_accessible_state (CLUTTER_ACTOR (menu_item), ATK_STATE_CHECKED);
  else
    clutter_actor_remove_accessible_state (CLUTTER_ACTOR (menu_item), ATK_STATE_CHECKED);
}

static gboolean
secure_to_icon_name (GBinding     *binding,
                     const GValue *from,
                     GValue       *to,
                     gpointer      user_data)
{
  g_value_set_string (to, g_value_get_boolean (from) ? "network-wireless-encrypted-symbolic" : "");
  return TRUE;
}

static ShellPopupBaseMenuItem *
network_item_new (ShellNetWirelessNetwork *network)
{
  ShellPopupBaseMenuItem *menu_item = g_object_new (SHELL_TYPE_POPUP_BASE_MENU_ITEM, NULL);
  ClutterActor *actor = CLUTTER_ACTOR (menu_item);
  NetworkItem *item = g_new0 (NetworkItem, 1);
  ClutterActor *icons;
  StIcon *signal_icon, *secure_icon, *selected_icon;

  item->network = g_object_ref (network);
  g_object_set_data_full (G_OBJECT (menu_item), "shell-network-item", item, network_item_free);

  st_widget_add_style_class_name (ST_WIDGET (menu_item), "nm-network-item");

  icons = g_object_new (ST_TYPE_BOX_LAYOUT, NULL);
  clutter_actor_add_child (actor, icons);

  signal_icon = g_object_new (ST_TYPE_ICON, "style-class", "popup-menu-icon", NULL);
  clutter_actor_add_child (icons, CLUTTER_ACTOR (signal_icon));

  secure_icon = g_object_new (ST_TYPE_ICON,
                              "style-class", "wireless-secure-icon",
                              "y-align", CLUTTER_ACTOR_ALIGN_END,
                              NULL);
  clutter_actor_add_child (icons, CLUTTER_ACTOR (secure_icon));

  item->label = g_object_new (ST_TYPE_LABEL, NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (item->label));

  selected_icon = g_object_new (ST_TYPE_ICON,
                                "style-class", "popup-menu-icon",
                                "icon-name", "object-select-symbolic",
                                NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (selected_icon));

  g_object_bind_property (network, "icon-name", signal_icon, "icon-name", G_BINDING_SYNC_CREATE);
  g_object_bind_property (network, "name", item->label, "text", G_BINDING_SYNC_CREATE);
  g_object_bind_property (network, "is-active", selected_icon, "visible", G_BINDING_SYNC_CREATE);
  g_object_bind_property_full (network, "secure", secure_icon, "icon-name", G_BINDING_SYNC_CREATE,
                               secure_to_icon_name, NULL, NULL, NULL);

  g_signal_connect_object (network, "notify::is-active",
                           G_CALLBACK (network_item_is_active_changed), menu_item, G_CONNECT_SWAPPED);
  g_signal_connect_object (network, "notify::secure",
                           G_CALLBACK (network_item_update_accessible_name), menu_item, G_CONNECT_SWAPPED);
  g_signal_connect_object (network, "notify::signal-strength",
                           G_CALLBACK (network_item_update_accessible_name), menu_item, G_CONNECT_SWAPPED);
  g_signal_connect_object (network, "notify::name",
                           G_CALLBACK (network_item_update_accessible_name), menu_item, G_CONNECT_SWAPPED);
  g_signal_connect_object (network, "notify::icon-name",
                           G_CALLBACK (network_item_update_accessible_name), menu_item, G_CONNECT_SWAPPED);
  network_item_update_accessible_name (menu_item);
  network_item_is_active_changed (menu_item);

  return menu_item;
}

static int
sort_network_items (gpointer a,
                    gpointer b)
{
  return net_wireless_network_compare (network_item_get (a)->network,
                                       network_item_get (b)->network);
}

/* NetWirelessDeviceItem: a Wi-Fi device and the networks it sees */

struct _ShellNetWirelessDeviceItem
{
  ShellNetSectionItem parent_instance;

  NMClient *client;
  NMDeviceWifi *device;
  char *device_name;
  gboolean single_device_mode;

  GPtrArray *networks;
  GHashTable *network_items; /* NetWirelessNetwork → menu item */
  NetItemSorter sorter;
  NMAccessPoint *active_ap;
};

G_DEFINE_FINAL_TYPE (ShellNetWirelessDeviceItem, net_wireless_device_item, NET_TYPE_SECTION_ITEM)

enum
{
  WDI_PROP_0,
  WDI_PROP_IS_HOTSPOT,
  WDI_PROP_SINGLE_DEVICE_MODE,
};

gboolean
net_wireless_device_item_get_is_hotspot (ShellNetWirelessDeviceItem *self)
{
  NMActiveConnection *active_connection;
  NMRemoteConnection *connection;
  NMSettingIPConfig *ip4config;

  if (!self->device)
    return FALSE;

  active_connection = nm_device_get_active_connection (NM_DEVICE (self->device));
  if (!active_connection)
    return FALSE;

  connection = nm_active_connection_get_connection (active_connection);
  if (!connection)
    return FALSE;

  ip4config = nm_connection_get_setting_ip4_config (NM_CONNECTION (connection));
  if (!ip4config)
    return FALSE;

  return g_strcmp0 (nm_setting_ip_config_get_method (ip4config),
                    NM_SETTING_IP4_CONFIG_METHOD_SHARED) == 0;
}

static char *
net_wireless_device_item_get_icon_name (ShellNetMenuItem *item)
{
  ShellNetWirelessDeviceItem *self = NET_WIRELESS_DEVICE_ITEM (item);

  if (!self->client || !nm_client_wireless_get_enabled (self->client))
    return g_strdup ("network-wireless-disabled-symbolic");

  switch (net_menu_item_get_state (item))
    {
    case NM_ACTIVE_CONNECTION_STATE_ACTIVATING:
    case NM_ACTIVE_CONNECTION_STATE_DEACTIVATING:
      return g_strdup ("network-wireless-acquiring-symbolic");

    case NM_ACTIVE_CONNECTION_STATE_ACTIVATED:
      if (net_wireless_device_item_get_is_hotspot (self))
        return g_strdup ("network-wireless-hotspot-symbolic");

      if (!net_can_reach_internet (self->client, NM_DEVICE (self->device)))
        return g_strdup ("network-wireless-no-route-symbolic");

      if (!self->active_ap)
        {
          if (nm_device_wifi_get_mode (self->device) != NM_802_11_MODE_ADHOC)
            g_info ("Network: an active wireless connection, in infrastructure mode, involves no access point?");

          return g_strdup ("network-wireless-offline-symbolic");
        }

      return g_strdup_printf ("network-wireless-signal-%s-symbolic",
                              net_signal_to_icon (nm_access_point_get_strength (self->active_ap)));

    default:
      return g_strdup ("network-wireless-signal-none-symbolic");
    }
}

static char *
net_wireless_device_item_get_name (ShellNetMenuItem *item)
{
  ShellNetWirelessDeviceItem *self = NET_WIRELESS_DEVICE_ITEM (item);
  NMActiveConnection *active_connection;
  GBytes *ssid;

  if (!self->device)
    return g_strdup (self->device_name);

  if (net_wireless_device_item_get_is_hotspot (self))
    /* Translators: %s is a network identifier */
    return g_strdup_printf (_("%s Hotspot"), self->device_name);

  ssid = self->active_ap ? nm_access_point_get_ssid (self->active_ap) : NULL;
  if (ssid)
    return net_ssid_to_label (ssid);

  /* The connection name, when connected to a hidden access point */
  active_connection = nm_device_get_active_connection (NM_DEVICE (self->device));
  if (active_connection)
    {
      NMRemoteConnection *connection = nm_active_connection_get_connection (active_connection);

      if (connection)
        return g_strdup (nm_connection_get_id (NM_CONNECTION (connection)));
    }

  return g_strdup (self->device_name);
}

static void
net_wireless_device_item_activate (ShellPopupBaseMenuItem *item,
                                   ClutterEvent           *event)
{
  ShellNetWirelessDeviceItem *self = NET_WIRELESS_DEVICE_ITEM (item);
  NMActiveConnection *active_connection;

  if (!net_wireless_device_item_get_is_hotspot (self))
    return;

  active_connection = nm_device_get_active_connection (NM_DEVICE (self->device));
  nm_client_deactivate_connection_async (self->client, active_connection, NULL, NULL, NULL);
}

static void
net_wireless_device_item_update_items_visibility (ShellNetWirelessDeviceItem *self)
{
  gboolean has_windows = shell_session_mode_get_has_windows (shell_session_mode_get_default ());
  guint n_visible = 0;
  guint i;

  for (i = 0; i < self->sorter.order->len; i++)
    {
      ClutterActor *menu_item = self->sorter.order->pdata[i];
      ShellNetWirelessNetwork *network = network_item_get (menu_item)->network;
      gboolean visible =
        (has_windows ||
         net_wireless_network_has_connections (network) ||
         net_wireless_network_can_autoconnect (network)) &&
        n_visible < MAX_VISIBLE_NETWORKS;

      shell_actor_set_visible (menu_item, visible);
      if (visible)
        n_visible++;
    }
}

static void
net_wireless_device_item_resort_item (ShellNetWirelessDeviceItem *self,
                                      ClutterActor               *menu_item)
{
  guint pos = net_item_sorter_upsert (&self->sorter, menu_item);

  shell_popup_menu_base_move_menu_item (net_section_item_get_section (NET_SECTION_ITEM (self)),
                                        G_OBJECT (menu_item), pos);
  net_wireless_device_item_update_items_visibility (self);
}

static void
on_network_resort (ShellNetWirelessNetwork    *network,
                   GParamSpec                 *pspec,
                   ShellNetWirelessDeviceItem *self)
{
  ClutterActor *menu_item = g_hash_table_lookup (self->network_items, network);

  if (menu_item)
    net_wireless_device_item_resort_item (self, menu_item);
}

static void
on_network_destroy (ShellNetWirelessNetwork    *network,
                    ShellNetWirelessDeviceItem *self)
{
  ClutterActor *menu_item = g_hash_table_lookup (self->network_items, network);

  g_signal_handlers_disconnect_by_data (network, self);
  g_ptr_array_remove (self->networks, network);

  if (menu_item)
    {
      net_item_sorter_delete (&self->sorter, menu_item);
      g_hash_table_remove (self->network_items, network);
      clutter_actor_destroy (menu_item);
    }
}

static void
on_network_item_activate (ShellPopupBaseMenuItem *menu_item,
                          ClutterEvent           *event)
{
  NetworkItem *item = network_item_get (menu_item);

  if (item->network->device)
    net_wireless_network_activate (item->network);
}

static void net_wireless_device_item_add_access_point (ShellNetWirelessDeviceItem *self,
                                                       NMAccessPoint         *ap);

static void
on_pending_ap_ssid (NMAccessPoint              *ap,
                    GParamSpec                 *pspec,
                    ShellNetWirelessDeviceItem *self)
{
  if (!nm_access_point_get_ssid (ap))
    return;

  g_signal_handlers_disconnect_by_func (ap, on_pending_ap_ssid, self);
  net_wireless_device_item_add_access_point (self, ap);
}

static void
net_wireless_device_item_add_access_point (ShellNetWirelessDeviceItem *self,
                                           NMAccessPoint              *ap)
{
  ShellNetWirelessNetwork *network = NULL;
  guint i;

  if (!nm_access_point_get_ssid (ap))
    {
      /* Not visible yet; wait for it to get an SSID */
      g_signal_handlers_disconnect_by_func (ap, on_pending_ap_ssid, self);
      g_signal_connect_object (ap, "notify::ssid", G_CALLBACK (on_pending_ap_ssid), self, 0);
      return;
    }

  for (i = 0; i < self->networks->len; i++)
    {
      if (net_wireless_network_check_access_point (self->networks->pdata[i], ap))
        {
          network = self->networks->pdata[i];
          break;
        }
    }

  if (!network)
    {
      ShellPopupBaseMenuItem *menu_item;
      guint pos;

      network = net_wireless_network_new (self->device);
      menu_item = network_item_new (network);
      g_signal_connect (menu_item, "activate", G_CALLBACK (on_network_item_activate), NULL);

      g_signal_connect_object (network, "notify::icon-name",
                               G_CALLBACK (on_network_resort), self, 0);
      g_signal_connect_object (network, "notify::is-active",
                               G_CALLBACK (on_network_resort), self, 0);
      g_signal_connect_object (network, "destroy",
                               G_CALLBACK (on_network_destroy), self, 0);

      g_hash_table_insert (self->network_items, network, menu_item);
      pos = net_item_sorter_upsert (&self->sorter, menu_item);
      shell_popup_menu_base_add_menu_item (net_section_item_get_section (NET_SECTION_ITEM (self)),
                                           G_OBJECT (menu_item), pos);
      g_ptr_array_add (self->networks, network);

      /* An access point no network takes doesn't get an empty one */
      if (!net_wireless_network_add_access_point (network, ap))
        net_wireless_network_destroy (network);
      return;
    }

  net_wireless_network_add_access_point (network, ap);
}

static void
net_wireless_device_item_remove_access_point (ShellNetWirelessDeviceItem *self,
                                              NMAccessPoint              *ap)
{
  ShellNetWirelessNetwork *network = NULL;
  guint i;

  g_signal_handlers_disconnect_by_func (ap, on_pending_ap_ssid, self);

  for (i = 0; i < self->networks->len; i++)
    {
      if (net_wireless_network_remove_access_point (self->networks->pdata[i], ap))
        {
          network = self->networks->pdata[i];
          break;
        }
    }

  if (!network || net_wireless_network_has_access_points (network))
    return;

  net_wireless_network_destroy (network);
}

static void
on_access_point_added (NMDeviceWifi               *device,
                       NMAccessPoint              *ap,
                       ShellNetWirelessDeviceItem *self)
{
  net_wireless_device_item_add_access_point (self, ap);
  net_wireless_device_item_update_items_visibility (self);
}

static void
on_access_point_removed (NMDeviceWifi               *device,
                         NMAccessPoint              *ap,
                         ShellNetWirelessDeviceItem *self)
{
  net_wireless_device_item_remove_access_point (self, ap);
  net_wireless_device_item_update_items_visibility (self);
}

static void
net_wireless_device_item_active_ap_changed (ShellNetWirelessDeviceItem *self)
{
  if (self->active_ap)
    g_signal_handlers_disconnect_by_data (self->active_ap, self);

  g_set_object (&self->active_ap, nm_device_wifi_get_active_access_point (self->device));

  if (self->active_ap)
    {
      g_signal_connect_swapped (self->active_ap, "notify::strength",
                                G_CALLBACK (net_menu_item_notify_icon_name), self);
      g_signal_connect_swapped (self->active_ap, "notify::ssid",
                                G_CALLBACK (net_menu_item_notify_name), self);
    }

  net_menu_item_notify_icon_name (NET_MENU_ITEM (self));
  net_menu_item_notify_name (NET_MENU_ITEM (self));
}

static void
net_wireless_device_item_active_connection_changed (ShellNetWirelessDeviceItem *self)
{
  net_menu_item_set_active_connection (NET_MENU_ITEM (self),
                                       nm_device_get_active_connection (NM_DEVICE (self->device)));
}

static void
net_wireless_device_item_available_connections_changed (ShellNetWirelessDeviceItem *self)
{
  const GPtrArray *connections = nm_device_get_available_connections (NM_DEVICE (self->device));
  guint i;

  for (i = 0; i < self->networks->len; i++)
    net_wireless_network_check_connections (self->networks->pdata[i], connections);
}

static void
on_wireless_state_changed (ShellNetWirelessDeviceItem *self)
{
  g_object_notify (G_OBJECT (self), "is-hotspot");
}

static void
net_wireless_device_item_set_single_device_mode (ShellNetWirelessDeviceItem *self,
                                                 gboolean                   single)
{
  single = !!single;
  if (self->single_device_mode == single)
    return;

  self->single_device_mode = single;
  g_object_notify (G_OBJECT (self), "single-device-mode");
  net_section_item_set_use_submenu (NET_SECTION_ITEM (self), !single);
}

void
net_wireless_device_item_set_device_name (ShellNetWirelessDeviceItem *self,
                                          const char                 *name)
{
  g_set_str (&self->device_name, name);
  net_menu_item_notify_name (NET_MENU_ITEM (self));
}

static void
net_wireless_device_item_dispose (GObject *object)
{
  ShellNetWirelessDeviceItem *self = NET_WIRELESS_DEVICE_ITEM (object);

  /* The NMClient's last unref, wherever it happens, resets every NMObject's
   * object-path and array properties and emits their notifies
   * (notify::available-connections, access-point-removed): with the
   * handlers still connected they would run on this half-disposed item,
   * with networks and device already NULL. */
  if (self->device)
    g_signal_handlers_disconnect_by_data (self->device, self);
  if (self->client)
    g_signal_handlers_disconnect_by_data (self->client, self);

  if (self->networks)
    {
      g_autoptr (GPtrArray) networks = g_ptr_array_copy (self->networks,
                                                         (GCopyFunc) g_object_ref, NULL);
      guint i;

      g_ptr_array_set_free_func (networks, g_object_unref);
      for (i = 0; i < networks->len; i++)
        net_wireless_network_destroy (networks->pdata[i]);
    }

  if (self->device)
    {
      const GPtrArray *aps = nm_device_wifi_get_access_points (self->device);
      guint i;

      for (i = 0; aps && i < aps->len; i++)
        g_signal_handlers_disconnect_by_func (aps->pdata[i], on_pending_ap_ssid, self);
    }

  if (self->active_ap)
    g_signal_handlers_disconnect_by_data (self->active_ap, self);
  g_clear_object (&self->active_ap);
  g_clear_pointer (&self->networks, g_ptr_array_unref);
  g_clear_pointer (&self->network_items, g_hash_table_unref);
  net_item_sorter_clear (&self->sorter);
  g_clear_object (&self->device);
  g_clear_object (&self->client);

  G_OBJECT_CLASS (net_wireless_device_item_parent_class)->dispose (object);
}

static void
net_wireless_device_item_finalize (GObject *object)
{
  g_free (NET_WIRELESS_DEVICE_ITEM (object)->device_name);

  G_OBJECT_CLASS (net_wireless_device_item_parent_class)->finalize (object);
}

static void
net_wireless_device_item_set_property (GObject      *object,
                                       guint         prop_id,
                                       const GValue *value,
                                       GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case WDI_PROP_SINGLE_DEVICE_MODE:
      net_wireless_device_item_set_single_device_mode (NET_WIRELESS_DEVICE_ITEM (object),
                                                       g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_wireless_device_item_get_property (GObject    *object,
                                       guint       prop_id,
                                       GValue     *value,
                                       GParamSpec *pspec)
{
  ShellNetWirelessDeviceItem *self = NET_WIRELESS_DEVICE_ITEM (object);

  switch (prop_id)
    {
    case WDI_PROP_IS_HOTSPOT:
      g_value_set_boolean (value, net_wireless_device_item_get_is_hotspot (self));
      break;
    case WDI_PROP_SINGLE_DEVICE_MODE:
      g_value_set_boolean (value, self->single_device_mode);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
net_wireless_device_item_class_init (ShellNetWirelessDeviceItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellNetMenuItemClass *item_class = NET_MENU_ITEM_CLASS (klass);

  object_class->dispose = net_wireless_device_item_dispose;
  object_class->finalize = net_wireless_device_item_finalize;
  object_class->set_property = net_wireless_device_item_set_property;
  object_class->get_property = net_wireless_device_item_get_property;

  SHELL_POPUP_BASE_MENU_ITEM_CLASS (klass)->activate = net_wireless_device_item_activate;

  item_class->get_icon_name = net_wireless_device_item_get_icon_name;
  item_class->get_name = net_wireless_device_item_get_name;

  g_object_class_install_property (object_class, WDI_PROP_IS_HOTSPOT,
    g_param_spec_boolean ("is-hotspot", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (object_class, WDI_PROP_SINGLE_DEVICE_MODE,
    g_param_spec_boolean ("single-device-mode", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
}

static void
net_wireless_device_item_init (ShellNetWirelessDeviceItem *self)
{
  self->device_name = g_strdup ("");
  self->networks = g_ptr_array_new ();
  self->network_items = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
  net_item_sorter_init (&self->sorter, sort_network_items, FALSE);
}

ShellNetWirelessDeviceItem *
net_wireless_device_item_new (NMClient *client,
                              NMDevice *device)
{
  ShellNetWirelessDeviceItem *self = g_object_new (NET_TYPE_WIRELESS_DEVICE_ITEM,
                                              "activatable", FALSE,
                                              NULL);
  const GPtrArray *aps;
  guint i;

  self->client = g_object_ref (client);
  self->device = g_object_ref (NM_DEVICE_WIFI (device));

  g_signal_connect_object (client, "notify::wireless-enabled",
                           G_CALLBACK (net_menu_item_notify_icon_name), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (client, "notify::connectivity",
                           G_CALLBACK (net_menu_item_notify_icon_name), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (client, "notify::primary-connection",
                           G_CALLBACK (net_menu_item_notify_icon_name), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (device, "notify::active-access-point",
                           G_CALLBACK (net_wireless_device_item_active_ap_changed), self,
                           G_CONNECT_SWAPPED);
  g_signal_connect_object (device, "notify::active-connection",
                           G_CALLBACK (net_wireless_device_item_active_connection_changed), self,
                           G_CONNECT_SWAPPED);
  g_signal_connect_object (device, "notify::available-connections",
                           G_CALLBACK (net_wireless_device_item_available_connections_changed), self,
                           G_CONNECT_SWAPPED);
  g_signal_connect_object (device, "state-changed",
                           G_CALLBACK (on_wireless_state_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (device, "access-point-added",
                           G_CALLBACK (on_access_point_added), self, 0);
  g_signal_connect_object (device, "access-point-removed",
                           G_CALLBACK (on_access_point_removed), self, 0);

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (net_wireless_device_item_update_items_visibility), self,
                           G_CONNECT_SWAPPED);

  net_section_item_set_use_submenu (NET_SECTION_ITEM (self), TRUE);

  aps = nm_device_wifi_get_access_points (self->device);
  for (i = 0; aps && i < aps->len; i++)
    net_wireless_device_item_add_access_point (self, aps->pdata[i]);

  net_wireless_device_item_active_ap_changed (self);
  net_wireless_device_item_active_connection_changed (self);
  net_wireless_device_item_available_connections_changed (self);
  net_wireless_device_item_update_items_visibility (self);

  return self;
}
