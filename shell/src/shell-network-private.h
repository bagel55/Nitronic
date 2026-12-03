/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What the network indicator's files share: the item sorter and helpers
 * in shell-network.c, the menu items (shell-network-items.c) and the
 * Quick Settings toggles (shell-network-toggles.c). Private to them.
 */

#pragma once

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

G_BEGIN_DECLS

#define WIFI_SCAN_FREQUENCY 15
#define MAX_VISIBLE_NETWORKS 8
typedef int (*NetSortFunc) (gpointer a,
                            gpointer b);

typedef struct
{
  GPtrArray *order;
  GPtrArray *mru;
  NetSortFunc sort;
} NetItemSorter;
typedef void (*ActivateConnectionFunc)   (gpointer      owner,
                                          NMConnection *connection);
typedef void (*DeactivateConnectionFunc) (gpointer            owner,
                                          NMActiveConnection *active_connection);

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
#define NET_TYPE_SECTION_ITEM (net_section_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetSectionItem, net_section_item, NET, SECTION_ITEM, ShellNetMenuItem)
struct _ShellNetSectionItemClass
{
  ShellNetMenuItemClass parent_class;
};
#define NET_TYPE_CONNECTION_ITEM (net_connection_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetConnectionItem, net_connection_item, NET, CONNECTION_ITEM, ShellNetMenuItem)
struct _ShellNetConnectionItemClass
{
  ShellNetMenuItemClass parent_class;
};
#define NET_TYPE_DEVICE_CONNECTION_ITEM (net_device_connection_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetDeviceConnectionItem, net_device_connection_item,
                      NET, DEVICE_CONNECTION_ITEM, ShellNetConnectionItem)
#define NET_TYPE_VPN_CONNECTION_ITEM (net_vpn_connection_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetVpnConnectionItem, net_vpn_connection_item,
                      NET, VPN_CONNECTION_ITEM, ShellNetConnectionItem)
#define NET_TYPE_DEVICE_ITEM (net_device_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNetDeviceItem, net_device_item, NET, DEVICE_ITEM, ShellNetSectionItem)
struct _ShellNetDeviceItemClass
{
  ShellNetSectionItemClass parent_class;

  void (* auto_connect) (ShellNetDeviceItem *self);
};
#define NET_TYPE_WIRED_DEVICE_ITEM (net_wired_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWiredDeviceItem, net_wired_device_item, NET, WIRED_DEVICE_ITEM, ShellNetDeviceItem)
#define NET_TYPE_MODEM_DEVICE_ITEM (net_modem_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetModemDeviceItem, net_modem_device_item, NET, MODEM_DEVICE_ITEM, ShellNetDeviceItem)
#define NET_TYPE_BT_DEVICE_ITEM (net_bt_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetBtDeviceItem, net_bt_device_item, NET, BT_DEVICE_ITEM, ShellNetDeviceItem)
#define NET_TYPE_WIRELESS_NETWORK (net_wireless_network_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWirelessNetwork, net_wireless_network, NET, WIRELESS_NETWORK, GObject)
#define NET_TYPE_WIRELESS_DEVICE_ITEM (net_wireless_device_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWirelessDeviceItem, net_wireless_device_item,
                      NET, WIRELESS_DEVICE_ITEM, ShellNetSectionItem)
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
#define NET_TYPE_VPN_TOGGLE (net_vpn_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetVpnToggle, net_vpn_toggle, NET, VPN_TOGGLE, ShellNetToggle)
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
#define NET_TYPE_WIRELESS_TOGGLE (net_wireless_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWirelessToggle, net_wireless_toggle, NET, WIRELESS_TOGGLE, ShellNetDeviceToggle)
#define NET_TYPE_WIRED_TOGGLE (net_wired_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetWiredToggle, net_wired_toggle, NET, WIRED_TOGGLE, ShellNetDeviceToggle)
#define NET_TYPE_BT_TOGGLE (net_bt_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetBtToggle, net_bt_toggle, NET, BT_TOGGLE, ShellNetDeviceToggle)
#define NET_TYPE_MODEM_TOGGLE (net_modem_toggle_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetModemToggle, net_modem_toggle, NET, MODEM_TOGGLE, ShellNetDeviceToggle)

const char *net_signal_to_icon (guint value);
char *net_ssid_to_label (GBytes *ssid);
void net_launch_settings_panel (const char *panel, ...);
gboolean net_can_reach_internet (NMClient *client,
                                 NMDevice *device);
void net_item_sorter_init (NetItemSorter *sorter,
                           NetSortFunc    sort,
                           gboolean    track_mru);
void net_item_sorter_clear (NetItemSorter *sorter);
guint net_item_sorter_upsert (NetItemSorter *sorter,
                              gpointer    item);
void net_item_sorter_delete (NetItemSorter *sorter,
                             gpointer    item);
gpointer net_item_sorter_first (NetItemSorter *sorter);
gpointer net_item_sorter_first_mru (NetItemSorter *sorter);
gboolean net_menu_item_get_is_active (ShellNetMenuItem *self);
void net_menu_item_notify_name (ShellNetMenuItem *self);
gint64 net_item_get_timestamp (gpointer item);
int net_sort_by_name (gpointer a,
                      gpointer b);
void net_menu_item_set_active_connection (ShellNetMenuItem   *self,
                                          NMActiveConnection *active_connection);
void net_connection_item_setup (ShellNetConnectionItem   *self,
                                gpointer                  owner,
                                ActivateConnectionFunc    activate_connection,
                                DeactivateConnectionFunc  deactivate_connection,
                                NMConnection             *connection);
void net_connection_item_update_for_connection (ShellNetConnectionItem *self,
                                                NMConnection           *connection);
void net_device_item_set_device_name (ShellNetDeviceItem *self,
                                      const char         *name);
void net_device_item_setup (ShellNetDeviceItem *self,
                            NMClient           *client,
                            NMDevice           *device);
gboolean net_modem_device_item_get_wwan_panel_supported (ShellNetModemDeviceItem *self);
void net_modem_device_item_setup (ShellNetModemDeviceItem *self);
gboolean net_wireless_device_item_get_is_hotspot (ShellNetWirelessDeviceItem *self);
void net_wireless_device_item_set_device_name (ShellNetWirelessDeviceItem *self,
                                               const char                 *name);
ShellNetWirelessDeviceItem *net_wireless_device_item_new (NMClient *client,
                                                          NMDevice *device);
void net_toggle_set_client (ShellNetToggle *self,
                            NMClient       *client);

G_END_DECLS
