/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-action-modes.h"
#include "shell-box-pointer.h"

G_BEGIN_DECLS

/**
 * ShellPopupOrnament:
 * @SHELL_POPUP_ORNAMENT_NONE: room for an ornament, but none shown
 * @SHELL_POPUP_ORNAMENT_DOT: a filled radio dot
 * @SHELL_POPUP_ORNAMENT_CHECK: a check mark
 * @SHELL_POPUP_ORNAMENT_HIDDEN: no ornament and no room for one
 * @SHELL_POPUP_ORNAMENT_NO_DOT: an empty radio dot
 */
typedef enum
{
  SHELL_POPUP_ORNAMENT_NONE,
  SHELL_POPUP_ORNAMENT_DOT,
  SHELL_POPUP_ORNAMENT_CHECK,
  SHELL_POPUP_ORNAMENT_HIDDEN,
  SHELL_POPUP_ORNAMENT_NO_DOT,
} ShellPopupOrnament;

typedef struct _ShellPopupMenuBase ShellPopupMenuBase;

/**
 * ShellPopupMenuActionFunc:
 * @event: (nullable): the event that activated the item
 * @user_data: user data
 *
 * Called when an item made with shell_popup_menu_base_add_action() is activated.
 */
typedef void (*ShellPopupMenuActionFunc) (ClutterEvent *event,
                                          gpointer      user_data);

/* Items */

#define SHELL_TYPE_POPUP_BASE_MENU_ITEM (shell_popup_base_menu_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPopupBaseMenuItem, shell_popup_base_menu_item,
                          SHELL, POPUP_BASE_MENU_ITEM, StBoxLayout)

/**
 * ShellPopupBaseMenuItemClass:
 * @activate: activates the item; the default emits #ShellPopupBaseMenuItem::activate
 * @set_parent_menu: called when the item is added to a menu
 * @sync_sensitive: applies #ShellPopupBaseMenuItem:sensitive, returns it
 */
struct _ShellPopupBaseMenuItemClass
{
  StBoxLayoutClass parent_class;

  void     (* activate)        (ShellPopupBaseMenuItem *self,
                                ClutterEvent           *event);
  void     (* set_parent_menu) (ShellPopupBaseMenuItem *self,
                                ShellPopupMenuBase     *menu);
  gboolean (* sync_sensitive)  (ShellPopupBaseMenuItem *self);
};

void                shell_popup_base_menu_item_activate        (ShellPopupBaseMenuItem *self,
                                                                ClutterEvent           *event);
gboolean            shell_popup_base_menu_item_get_active      (ShellPopupBaseMenuItem *self);
void                shell_popup_base_menu_item_set_active      (ShellPopupBaseMenuItem *self,
                                                                gboolean                active);
gboolean            shell_popup_base_menu_item_get_sensitive   (ShellPopupBaseMenuItem *self);
void                shell_popup_base_menu_item_set_sensitive   (ShellPopupBaseMenuItem *self,
                                                                gboolean                sensitive);
gboolean            shell_popup_base_menu_item_sync_sensitive  (ShellPopupBaseMenuItem *self);
ShellPopupOrnament  shell_popup_base_menu_item_get_ornament    (ShellPopupBaseMenuItem *self);
void                shell_popup_base_menu_item_set_ornament    (ShellPopupBaseMenuItem *self,
                                                                ShellPopupOrnament      ornament);
gboolean            shell_popup_base_menu_item_get_activatable (ShellPopupBaseMenuItem *self);
ShellPopupMenuBase *shell_popup_base_menu_item_get_parent_menu (ShellPopupBaseMenuItem *self);
void                shell_popup_base_menu_item_set_parent_menu (ShellPopupBaseMenuItem *self,
                                                                ShellPopupMenuBase     *menu);
GObject            *shell_popup_base_menu_item_get_top_menu    (ShellPopupBaseMenuItem *self);
StIcon             *shell_popup_base_menu_item_get_ornament_icon (ShellPopupBaseMenuItem *self);

#define SHELL_TYPE_POPUP_MENU_ITEM (shell_popup_menu_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPopupMenuItem, shell_popup_menu_item,
                          SHELL, POPUP_MENU_ITEM, ShellPopupBaseMenuItem)

struct _ShellPopupMenuItemClass
{
  ShellPopupBaseMenuItemClass parent_class;
};

ShellPopupMenuItem *shell_popup_menu_item_new       (const char         *text);
StLabel            *shell_popup_menu_item_get_label (ShellPopupMenuItem *self);

#define SHELL_TYPE_POPUP_SEPARATOR_MENU_ITEM (shell_popup_separator_menu_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellPopupSeparatorMenuItem, shell_popup_separator_menu_item,
                      SHELL, POPUP_SEPARATOR_MENU_ITEM, ShellPopupBaseMenuItem)

ShellPopupSeparatorMenuItem *shell_popup_separator_menu_item_new       (const char                  *text);
StLabel                     *shell_popup_separator_menu_item_get_label (ShellPopupSeparatorMenuItem *self);

#define SHELL_TYPE_POPUP_SWITCH_MENU_ITEM (shell_popup_switch_menu_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPopupSwitchMenuItem, shell_popup_switch_menu_item,
                          SHELL, POPUP_SWITCH_MENU_ITEM, ShellPopupBaseMenuItem)

struct _ShellPopupSwitchMenuItemClass
{
  ShellPopupBaseMenuItemClass parent_class;
};

ShellPopupSwitchMenuItem *shell_popup_switch_menu_item_new        (const char               *text,
                                                                   gboolean                  active);
StLabel                  *shell_popup_switch_menu_item_get_label  (ShellPopupSwitchMenuItem *self);
gboolean                  shell_popup_switch_menu_item_get_state  (ShellPopupSwitchMenuItem *self);
void                      shell_popup_switch_menu_item_set_state  (ShellPopupSwitchMenuItem *self,
                                                                   gboolean                  state);
void                      shell_popup_switch_menu_item_toggle     (ShellPopupSwitchMenuItem *self);
void                      shell_popup_switch_menu_item_set_status (ShellPopupSwitchMenuItem *self,
                                                                   const char               *text);

#define SHELL_TYPE_POPUP_IMAGE_MENU_ITEM (shell_popup_image_menu_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPopupImageMenuItem, shell_popup_image_menu_item,
                          SHELL, POPUP_IMAGE_MENU_ITEM, ShellPopupBaseMenuItem)

struct _ShellPopupImageMenuItemClass
{
  ShellPopupBaseMenuItemClass parent_class;
};

ShellPopupImageMenuItem *shell_popup_image_menu_item_new            (const char              *text,
                                                                     const char              *icon_name);
ShellPopupImageMenuItem *shell_popup_image_menu_item_new_with_gicon (const char              *text,
                                                                     GIcon                   *gicon);
StLabel                 *shell_popup_image_menu_item_get_label      (ShellPopupImageMenuItem *self);
StIcon                  *shell_popup_image_menu_item_get_icon       (ShellPopupImageMenuItem *self);
void                     shell_popup_image_menu_item_set_icon_name  (ShellPopupImageMenuItem *self,
                                                                     const char              *icon_name);
void                     shell_popup_image_menu_item_set_gicon      (ShellPopupImageMenuItem *self,
                                                                     GIcon                   *gicon);

/* Menus */

#define SHELL_TYPE_POPUP_MENU_BASE (shell_popup_menu_base_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPopupMenuBase, shell_popup_menu_base,
                          SHELL, POPUP_MENU_BASE, GObject)

/**
 * ShellPopupMenuBaseClass:
 * @open: shows the menu; returns whether the open state changed
 * @close: hides the menu; returns whether the open state changed
 * @get_sensitive: whether the menu is sensitive, including its parents
 * @destroy: closes and destroys the menu and its actor
 * @is_empty: whether the menu has nothing to show
 */
struct _ShellPopupMenuBaseClass
{
  GObjectClass parent_class;

  gboolean (* open)          (ShellPopupMenuBase  *self,
                              ShellPopupAnimation  animation);
  gboolean (* close)         (ShellPopupMenuBase  *self,
                              ShellPopupAnimation  animation);
  gboolean (* get_sensitive) (ShellPopupMenuBase  *self);
  void     (* destroy)       (ShellPopupMenuBase  *self);
  gboolean (* is_empty)      (ShellPopupMenuBase  *self);
};

ShellPopupMenuBase *shell_popup_menu_base_get_for_actor   (ClutterActor        *actor);

gboolean      shell_popup_menu_base_open                  (ShellPopupMenuBase  *self,
                                                           ShellPopupAnimation  animation);
gboolean      shell_popup_menu_base_close                 (ShellPopupMenuBase  *self,
                                                           ShellPopupAnimation  animation);
void          shell_popup_menu_base_toggle                (ShellPopupMenuBase  *self);
void          shell_popup_menu_base_destroy               (ShellPopupMenuBase  *self);
gboolean      shell_popup_menu_base_get_is_open           (ShellPopupMenuBase  *self);
ClutterActor *shell_popup_menu_base_get_actor             (ShellPopupMenuBase  *self);
void          shell_popup_menu_base_set_actor             (ShellPopupMenuBase  *self,
                                                           ClutterActor        *actor);
StBoxLayout  *shell_popup_menu_base_get_box               (ShellPopupMenuBase  *self);
ClutterActor *shell_popup_menu_base_get_source_actor      (ShellPopupMenuBase  *self);
ClutterActor *shell_popup_menu_base_get_focus_actor       (ShellPopupMenuBase  *self);
void          shell_popup_menu_base_set_focus_actor       (ShellPopupMenuBase  *self,
                                                           ClutterActor        *actor);
gboolean      shell_popup_menu_base_get_sensitive         (ShellPopupMenuBase  *self);
void          shell_popup_menu_base_set_sensitive         (ShellPopupMenuBase  *self,
                                                           gboolean             sensitive);
ShellPopupMenuBase *shell_popup_menu_base_get_parent_menu (ShellPopupMenuBase  *self);
void          shell_popup_menu_base_set_parent_menu       (ShellPopupMenuBase  *self,
                                                           ShellPopupMenuBase  *parent);
ShellPopupMenuBase *shell_popup_menu_base_get_top_menu    (ShellPopupMenuBase  *self);
ShellPopupBaseMenuItem *shell_popup_menu_base_get_active_item (ShellPopupMenuBase *self);

void          shell_popup_menu_base_add_menu_item         (ShellPopupMenuBase  *self,
                                                           GObject             *item,
                                                           int                  position);
void          shell_popup_menu_base_move_menu_item        (ShellPopupMenuBase  *self,
                                                           GObject             *item,
                                                           int                  position);
GList        *shell_popup_menu_base_get_menu_items        (ShellPopupMenuBase  *self);
guint         shell_popup_menu_base_get_n_menu_items      (ShellPopupMenuBase  *self);
GObject      *shell_popup_menu_base_get_first_menu_item   (ShellPopupMenuBase  *self);
void          shell_popup_menu_base_remove_all            (ShellPopupMenuBase  *self);
gboolean      shell_popup_menu_base_is_empty              (ShellPopupMenuBase  *self);
void          shell_popup_menu_base_item_activated        (ShellPopupMenuBase  *self,
                                                           ShellPopupAnimation  animation);
ShellPopupMenuItem *shell_popup_menu_base_add_action      (ShellPopupMenuBase       *self,
                                                           const char               *title,
                                                           ShellPopupMenuActionFunc  callback,
                                                           gpointer                  user_data,
                                                           GDestroyNotify            destroy);
ShellPopupImageMenuItem *shell_popup_menu_base_add_image_action (ShellPopupMenuBase       *self,
                                                                 const char               *title,
                                                                 const char               *icon_name,
                                                                 ShellPopupMenuActionFunc  callback,
                                                                 gpointer                  user_data,
                                                                 GDestroyNotify            destroy);
ShellPopupMenuItem *shell_popup_menu_base_add_settings_action (ShellPopupMenuBase *self,
                                                               const char         *title,
                                                               const char         *desktop_file);

#define SHELL_TYPE_POPUP_MENU (shell_popup_menu_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPopupMenu, shell_popup_menu, SHELL, POPUP_MENU, ShellPopupMenuBase)

struct _ShellPopupMenuClass
{
  ShellPopupMenuBaseClass parent_class;
};

ShellPopupMenu  *shell_popup_menu_new                  (ClutterActor   *source_actor,
                                                        float           arrow_alignment,
                                                        StSide          arrow_side);
ShellBoxPointer *shell_popup_menu_get_box_pointer      (ShellPopupMenu *self);
void             shell_popup_menu_set_arrow_origin     (ShellPopupMenu *self,
                                                        float           origin);
void             shell_popup_menu_set_source_alignment (ShellPopupMenu *self,
                                                        float           alignment);

#define SHELL_TYPE_POPUP_SUB_MENU (shell_popup_sub_menu_get_type ())
G_DECLARE_FINAL_TYPE (ShellPopupSubMenu, shell_popup_sub_menu, SHELL, POPUP_SUB_MENU, ShellPopupMenuBase)

#define SHELL_TYPE_POPUP_MENU_SECTION (shell_popup_menu_section_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPopupMenuSection, shell_popup_menu_section,
                          SHELL, POPUP_MENU_SECTION, ShellPopupMenuBase)

struct _ShellPopupMenuSectionClass
{
  ShellPopupMenuBaseClass parent_class;
};

ShellPopupMenuSection *shell_popup_menu_section_new (void);

#define SHELL_TYPE_POPUP_DUMMY_MENU (shell_popup_dummy_menu_get_type ())
G_DECLARE_FINAL_TYPE (ShellPopupDummyMenu, shell_popup_dummy_menu,
                      SHELL, POPUP_DUMMY_MENU, ShellPopupMenuBase)

ShellPopupDummyMenu *shell_popup_dummy_menu_new (ClutterActor *source_actor);

#define SHELL_TYPE_POPUP_SUB_MENU_MENU_ITEM (shell_popup_sub_menu_menu_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellPopupSubMenuMenuItem, shell_popup_sub_menu_menu_item,
                      SHELL, POPUP_SUB_MENU_MENU_ITEM, ShellPopupBaseMenuItem)

ShellPopupSubMenuMenuItem *shell_popup_sub_menu_menu_item_new               (const char                *text,
                                                                             gboolean                   want_icon);
ShellPopupSubMenu         *shell_popup_sub_menu_menu_item_get_menu          (ShellPopupSubMenuMenuItem *self);
StLabel                   *shell_popup_sub_menu_menu_item_get_label         (ShellPopupSubMenuMenuItem *self);
StIcon                    *shell_popup_sub_menu_menu_item_get_icon          (ShellPopupSubMenuMenuItem *self);
void                       shell_popup_sub_menu_menu_item_set_submenu_shown (ShellPopupSubMenuMenuItem *self,
                                                                             gboolean                   open);

/* Manager */

#define SHELL_TYPE_POPUP_MENU_MANAGER (shell_popup_menu_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellPopupMenuManager, shell_popup_menu_manager,
                      SHELL, POPUP_MENU_MANAGER, GObject)

ShellPopupMenuManager *shell_popup_menu_manager_new             (ShellActionMode        action_mode);
void                   shell_popup_menu_manager_add_menu        (ShellPopupMenuManager *self,
                                                                 ShellPopupMenuBase    *menu,
                                                                 int                    position);
void                   shell_popup_menu_manager_remove_menu     (ShellPopupMenuManager *self,
                                                                 ShellPopupMenuBase    *menu);
ShellPopupMenuBase    *shell_popup_menu_manager_get_active_menu (ShellPopupMenuManager *self);

StIcon *shell_popup_arrow_icon (StSide side);

G_END_DECLS
