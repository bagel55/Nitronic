/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

/* A node of an app's menu (com.canonical.dbusmenu) */
typedef struct _ShellTrayMenuNode ShellTrayMenuNode;
struct _ShellTrayMenuNode
{
  int id;
  char *label;
  GIcon *icon;
  gboolean enabled;
  gboolean visible;
  gboolean separator;
  gboolean submenu;
  int toggle;        /* 0 none, 1 check, 2 radio */
  gboolean toggled;
  GPtrArray *children; /* ShellTrayMenuNode */
};

void shell_tray_menu_node_free (ShellTrayMenuNode *node);

/* One app's tray icon (org.kde.StatusNotifierItem) */
#define SHELL_TYPE_TRAY_ITEM (shell_tray_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellTrayItem, shell_tray_item, SHELL, TRAY_ITEM, GObject)

const char        *shell_tray_item_get_key        (ShellTrayItem *item);
const char        *shell_tray_item_get_title      (ShellTrayItem *item);
const char        *shell_tray_item_get_tooltip    (ShellTrayItem *item);
gboolean           shell_tray_item_get_visible    (ShellTrayItem *item);
gboolean           shell_tray_item_get_attention  (ShellTrayItem *item);
GIcon             *shell_tray_item_get_icon       (ShellTrayItem *item);
gboolean           shell_tray_item_has_menu       (ShellTrayItem *item);
gboolean           shell_tray_item_is_menu        (ShellTrayItem *item);
ShellTrayMenuNode *shell_tray_item_get_menu       (ShellTrayItem *item);
void               shell_tray_item_activate       (ShellTrayItem *item,
                                                   int            x,
                                                   int            y);
void               shell_tray_item_secondary_activate (ShellTrayItem *item,
                                                       int            x,
                                                       int            y);
void               shell_tray_item_scroll         (ShellTrayItem *item,
                                                   int            delta,
                                                   gboolean       horizontal);
void               shell_tray_item_menu_about_to_show (ShellTrayItem *item,
                                                       int            id);
void               shell_tray_item_menu_clicked   (ShellTrayItem *item,
                                                   int            id,
                                                   guint32        timestamp);

/* Owns org.kde.StatusNotifierWatcher, or follows another one */
#define SHELL_TYPE_TRAY_WATCHER (shell_tray_watcher_get_type ())
G_DECLARE_FINAL_TYPE (ShellTrayWatcher, shell_tray_watcher, SHELL, TRAY_WATCHER, GObject)

ShellTrayWatcher *shell_tray_watcher_get_default (void);
GList            *shell_tray_watcher_get_items   (ShellTrayWatcher *watcher);

G_END_DECLS
