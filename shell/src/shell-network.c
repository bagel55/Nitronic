/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Network: Quick Settings toggles for wired, Wi-Fi, mobile broadband,
 * Bluetooth tethering and VPN connections, the top bar icon for the main
 * connection, notifications when activating a connection fails, and the
 * captive portal sign-in.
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

#define WIFI_SCAN_FREQUENCY 15
#define MAX_VISIBLE_NETWORKS 8

#define PORTAL_HELPER_NAME "io.github.bagel55.Nitronic.Shell.PortalHelper"
#define PORTAL_HELPER_PATH "/io/github/bagel55/Nitronic/Shell/PortalHelper"

typedef enum
{
  PORTAL_HELPER_RESULT_CANCELLED,
  PORTAL_HELPER_RESULT_COMPLETED,
  PORTAL_HELPER_RESULT_RECHECK,
} PortalHelperResult;

/* Helpers */

static const char *
signal_to_icon (guint value)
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

static char *
ssid_to_label (GBytes *ssid)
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
    g_message ("Failed to launch Settings panel: %s", error->message);
}

/* NULL-terminated arguments */
static void
launch_settings_panel (const char *panel,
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

static gboolean
can_reach_internet (NMClient *client,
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

typedef int (*SortFunc) (gpointer a,
                         gpointer b);

typedef struct
{
  GPtrArray *order;
  GPtrArray *mru;
  SortFunc sort;
} ItemSorter;

static gint64 item_get_timestamp (gpointer item);

static int
sort_by_mru (gpointer a,
             gpointer b)
{
  gint64 diff = item_get_timestamp (b) - item_get_timestamp (a);

  return diff < 0 ? -1 : diff > 0 ? 1 : 0;
}

static void
item_sorter_init (ItemSorter *sorter,
                  SortFunc    sort,
                  gboolean    track_mru)
{
  sorter->order = g_ptr_array_new ();
  sorter->mru = track_mru ? g_ptr_array_new () : NULL;
  sorter->sort = sort;
}

static void
item_sorter_clear (ItemSorter *sorter)
{
  g_clear_pointer (&sorter->order, g_ptr_array_unref);
  g_clear_pointer (&sorter->mru, g_ptr_array_unref);
}

static guint
lower_bound (GPtrArray *array,
             gpointer   value,
             SortFunc   cmp)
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
             SortFunc   cmp)
{
  guint pos;

  g_ptr_array_remove (array, item);
  pos = lower_bound (array, item, cmp);
  g_ptr_array_insert (array, pos, item);
  return pos;
}

static guint
item_sorter_upsert (ItemSorter *sorter,
                    gpointer    item)
{
  if (sorter->mru)
    upsert_into (sorter->mru, item, sort_by_mru);

  return upsert_into (sorter->order, item, sorter->sort);
}

static void
item_sorter_delete (ItemSorter *sorter,
                    gpointer    item)
{
  if (sorter->mru)
    g_ptr_array_remove (sorter->mru, item);
  g_ptr_array_remove (sorter->order, item);
}

static gpointer
item_sorter_first (ItemSorter *sorter)
{
  return sorter->order->len > 0 ? sorter->order->pdata[0] : NULL;
}

static gpointer
item_sorter_first_mru (ItemSorter *sorter)
{
  return sorter->mru->len > 0 ? sorter->mru->pdata[0] : NULL;
}

/* NetMenuItem: an item that may stand for an active connection */

#define NET_TYPE_MENU_ITEM (net_menu_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetMenuItem, net_menu_item, NET, MENU_ITEM, ShellPopupBaseMenuItem)

struct _ShellNetMenuItemClass
{
  ShellPopupBaseMenuItemClass parent_class;

  char  * (* get_name)      (ShellNetMenuItem *self);
  char  * (* get_icon_name) (ShellNetMenuItem *self);
  gint64  (* get_timestamp) (ShellNetMenuItem *self);
  void    (* sync)          (ShellNetMenuItem *self);
  void    (* active_connection_state_changed) (ShellNetMenuItem *self);
};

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

static gboolean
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

static void
net_menu_item_notify_name (ShellNetMenuItem *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_NAME]);
}

static void
net_menu_item_notify_icon_name (ShellNetMenuItem *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_ICON_NAME]);
}

static gint64
item_get_timestamp (gpointer item)
{
  return NET_MENU_ITEM_GET_CLASS (item)->get_timestamp (item);
}

static int
sort_by_name (gpointer a,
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

static void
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

#define NET_TYPE_SECTION_ITEM (net_section_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetSectionItem, net_section_item, NET, SECTION_ITEM, ShellNetMenuItem)

struct _ShellNetSectionItemClass
{
  ShellNetMenuItemClass parent_class;
};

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

typedef void (*ActivateConnectionFunc)   (gpointer      owner,
                                          NMConnection *connection);
typedef void (*DeactivateConnectionFunc) (gpointer            owner,
                                          NMActiveConnection *active_connection);

#define NET_TYPE_CONNECTION_ITEM (net_connection_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetConnectionItem, net_connection_item, NET, CONNECTION_ITEM, ShellNetMenuItem)

struct _ShellNetConnectionItemClass
{
  ShellNetMenuItemClass parent_class;
};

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

static void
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
static void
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

#define NET_TYPE_DEVICE_CONNECTION_ITEM (net_device_connection_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetDeviceConnectionItem, net_device_connection_item,
                      NET, DEVICE_CONNECTION_ITEM, ShellNetConnectionItem)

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

#define NET_TYPE_VPN_CONNECTION_ITEM (net_vpn_connection_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetVpnConnectionItem, net_vpn_connection_item,
                      NET, VPN_CONNECTION_ITEM, ShellNetConnectionItem)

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

#define NET_TYPE_DEVICE_ITEM (net_device_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetDeviceItem, net_device_item, NET, DEVICE_ITEM, ShellNetSectionItem)

struct _ShellNetDeviceItemClass
{
  ShellNetSectionItemClass parent_class;

  void (* auto_connect) (ShellNetDeviceItem *self);
};

typedef struct
{
  NMClient *client;
  NMDevice *device;
  char *device_name;
  gboolean single_device_mode;

  GHashTable *connection_items; /* NMConnection → NetDeviceConnectionItem */
  ItemSorter sorter;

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

static void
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
  gpointer first = priv->sorter.mru ? item_sorter_first_mru (&priv->sorter) : NULL;

  return first ? item_get_timestamp (first) : 0;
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
  gpointer last_used = item_sorter_first_mru (&priv->sorter);
  gpointer first;

  if (last_used && item_get_timestamp (last_used) > 0)
    return last_used;

  first = item_sorter_first (&priv->sorter);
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
  guint pos = item_sorter_upsert (&priv->sorter, item);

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

  pos = item_sorter_upsert (&priv->sorter, item);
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
  item_sorter_delete (&priv->sorter, item);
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

static void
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
  g_clear_pointer (&priv->connection_items, g_hash_table_unref);
  item_sorter_clear (&priv->sorter);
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
  item_sorter_init (&priv->sorter, sort_by_name, TRUE);
}

/* Wired */

#define NET_TYPE_WIRED_DEVICE_ITEM (net_wired_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWiredDeviceItem, net_wired_device_item, NET, WIRED_DEVICE_ITEM, ShellNetDeviceItem)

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
      return g_strdup (can_reach_internet (priv->client, priv->device)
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

#define NET_TYPE_MODEM_DEVICE_ITEM (net_modem_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetModemDeviceItem, net_modem_device_item, NET, MODEM_DEVICE_ITEM, ShellNetDeviceItem)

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
                              signal_to_icon (self->modem ? shell_modem_get_signal_quality (self->modem) : 0));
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

static gboolean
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
    launch_settings_panel ("wwan", "show-device", nm_device_get_udi (device), NULL);
  else
    launch_settings_panel ("network", "connect-3g", nm_device_get_path (device), NULL);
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
  g_clear_object (&NET_MODEM_DEVICE_ITEM (object)->modem);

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

static void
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

#define NET_TYPE_BT_DEVICE_ITEM (net_bt_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetBtDeviceItem, net_bt_device_item, NET, BT_DEVICE_ITEM, ShellNetDeviceItem)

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

#define NET_TYPE_WIRELESS_NETWORK (net_wireless_network_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWirelessNetwork, net_wireless_network, NET, WIRELESS_NETWORK, GObject)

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
                          signal_to_icon (nm_access_point_get_strength (self->best_ap)));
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
      launch_settings_panel ("wifi", "connect-8021x-wifi",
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

#define NET_TYPE_WIRELESS_DEVICE_ITEM (net_wireless_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWirelessDeviceItem, net_wireless_device_item,
                      NET, WIRELESS_DEVICE_ITEM, ShellNetSectionItem)

struct _ShellNetWirelessDeviceItem
{
  ShellNetSectionItem parent_instance;

  NMClient *client;
  NMDeviceWifi *device;
  char *device_name;
  gboolean single_device_mode;

  GPtrArray *networks;
  GHashTable *network_items; /* NetWirelessNetwork → menu item */
  ItemSorter sorter;
  NMAccessPoint *active_ap;
};

G_DEFINE_FINAL_TYPE (ShellNetWirelessDeviceItem, net_wireless_device_item, NET_TYPE_SECTION_ITEM)

enum
{
  WDI_PROP_0,
  WDI_PROP_IS_HOTSPOT,
  WDI_PROP_SINGLE_DEVICE_MODE,
};

static gboolean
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

      if (!can_reach_internet (self->client, NM_DEVICE (self->device)))
        return g_strdup ("network-wireless-no-route-symbolic");

      if (!self->active_ap)
        {
          if (nm_device_wifi_get_mode (self->device) != NM_802_11_MODE_ADHOC)
            g_info ("An active wireless connection, in infrastructure mode, involves no access point?");

          return g_strdup ("network-wireless-offline-symbolic");
        }

      return g_strdup_printf ("network-wireless-signal-%s-symbolic",
                              signal_to_icon (nm_access_point_get_strength (self->active_ap)));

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
    return ssid_to_label (ssid);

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
  guint pos = item_sorter_upsert (&self->sorter, menu_item);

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
      item_sorter_delete (&self->sorter, menu_item);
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
      pos = item_sorter_upsert (&self->sorter, menu_item);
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

static void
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
  item_sorter_clear (&self->sorter);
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
  item_sorter_init (&self->sorter, sort_network_items, FALSE);
}

static ShellNetWirelessDeviceItem *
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

/* NetToggle: a Quick Settings toggle listing items */

#define NET_TYPE_TOGGLE (net_toggle_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetToggle, net_toggle, NET, TOGGLE, ShellQuickMenuToggle)

struct _ShellNetToggleClass
{
  ShellQuickMenuToggleClass parent_class;

  void          (* set_client)         (ShellNetToggle  *self,
                                        NMClient   *client);
  void          (* load_initial_items) (ShellNetToggle  *self);
  char        * (* get_default_name)   (ShellNetToggle  *self);
  char        * (* transform_subtitle) (ShellNetToggle  *self,
                                        const char *source);
  void          (* update_checked)     (ShellNetToggle  *self);
  ShellNetMenuItem * (* get_primary_item)   (ShellNetToggle  *self);
  void          (* sync)               (ShellNetToggle  *self);
  void          (* activate_toggle)    (ShellNetToggle  *self);
  void          (* setup)              (ShellNetToggle  *self);
};

typedef struct
{
  NMClient *client;
  GHashTable *items; /* NMConnection or NMDevice → NetMenuItem */
  ItemSorter sorter;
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
  last_used = item_sorter_first_mru (&priv->sorter);
  if (last_used && item_get_timestamp (last_used) > 0)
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
  guint pos = item_sorter_upsert (&priv->sorter, item);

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
  pos = item_sorter_upsert (&priv->sorter, item);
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

  item_sorter_delete (&priv->sorter, item);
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
      item_sorter_delete (&priv->sorter, item);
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

static void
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
  item_sorter_clear (&priv->sorter);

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
  item_sorter_init (&priv->sorter, sort_by_name, TRUE);
}

/* VPN */

#define NET_TYPE_VPN_TOGGLE (net_vpn_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetVpnToggle, net_vpn_toggle, NET, VPN_TOGGLE, ShellNetToggle)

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
net_vpn_toggle_class_init (ShellNetVpnToggleClass *klass)
{
  NET_TOGGLE_CLASS (klass)->setup = net_vpn_toggle_setup;
  ShellNetToggleClass *toggle_class = NET_TOGGLE_CLASS (klass);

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
    shell_popup_menu_base_add_settings_action (menu, _("VPN Settings"), "gnome-network-panel.desktop");
  }
}

static void
net_vpn_toggle_init (ShellNetVpnToggle *self)
{
}

/* NetDeviceToggle: devices of one type */

#define NET_TYPE_DEVICE_TOGGLE (net_device_toggle_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetDeviceToggle, net_device_toggle, NET, DEVICE_TOGGLE, ShellNetToggle)

struct _ShellNetDeviceToggleClass
{
  ShellNetToggleClass parent_class;

  ShellNetMenuItem * (* create_device_item) (ShellNetDeviceToggle *self,
                                        NMDevice        *device);
  gboolean      (* should_show_device) (ShellNetDeviceToggle *self,
                                        NMDevice        *device);
};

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
      g_info ("%s emitted state-changed without actually changing state",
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

#define NET_TYPE_WIRELESS_TOGGLE (net_wireless_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWirelessToggle, net_wireless_toggle, NET, WIRELESS_TOGGLE, ShellNetDeviceToggle)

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
      g_warning ("Failed to scan for Wi-Fi networks: %s", error->message);
      scan_request_finish (request);
      return;
    }

  if (!request->toggle)
    {
      scan_request_finish (request);
      return;
    }

  request->poll_id = g_timeout_add (1500, on_scan_poll, request);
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
    shell_popup_menu_base_add_settings_action (menu, _("All Networks"), "gnome-wifi-panel.desktop");
  }
}

static void
net_wireless_toggle_init (ShellNetWirelessToggle *self)
{
}

/* Wired */

#define NET_TYPE_WIRED_TOGGLE (net_wired_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWiredToggle, net_wired_toggle, NET, WIRED_TOGGLE, ShellNetDeviceToggle)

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
                                               _("Wired Settings"), "gnome-network-panel.desktop");
  }
}

static void
net_wired_toggle_init (ShellNetWiredToggle *self)
{
}

/* Bluetooth tethering */

#define NET_TYPE_BT_TOGGLE (net_bt_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetBtToggle, net_bt_toggle, NET, BT_TOGGLE, ShellNetDeviceToggle)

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
                                               _("Bluetooth Settings"), "gnome-network-panel.desktop");
  }
}

static void
net_bt_toggle_init (ShellNetBtToggle *self)
{
}

/* Mobile broadband */

#define NET_TYPE_MODEM_TOGGLE (net_modem_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetModemToggle, net_modem_toggle, NET, MODEM_TOGGLE, ShellNetDeviceToggle)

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
                                                                     "gnome-wwan-panel.desktop");
    self->legacy_settings = shell_popup_menu_base_add_settings_action (menu, settings_label,
                                                                       "gnome-network-panel.desktop");
    net_modem_toggle_sync (NET_TOGGLE (self));
  }
}

static void
net_modem_toggle_init (ShellNetModemToggle *self)
{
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
      g_message ("Invalid result from portal helper: %u", result);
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
        g_warning ("Error launching the portal helper: %s", error->message);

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
      g_message ("No permission to control network connections: %s", error->message);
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
      g_warning ("Failed to talk to NetworkManager: %s", error->message);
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

  g_object_bind_property (client, "nm-running", self, "visible", G_BINDING_SYNC_CREATE);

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
      g_autofree char *ssid = ssid_to_label (wireless ? nm_setting_wireless_get_ssid (wireless) : NULL);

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
      g_message ("Invalid connection type: %s", connection_type);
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
  g_warning ("error initializing the NetworkManager Agent: %s", error->message);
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
