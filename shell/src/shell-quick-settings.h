/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-popup-menu.h"
#include "shell-slider.h"

G_BEGIN_DECLS

#define SHELL_QUICK_SETTINGS_ANIMATION_TIME 400

#define SHELL_TYPE_QUICK_TOGGLE_MENU (shell_quick_toggle_menu_get_type ())
G_DECLARE_FINAL_TYPE (ShellQuickToggleMenu, shell_quick_toggle_menu,
                      SHELL, QUICK_TOGGLE_MENU, ShellPopupMenuBase)

ShellQuickToggleMenu *shell_quick_toggle_menu_new               (ClutterActor         *source_actor);
void                  shell_quick_toggle_menu_set_header        (ShellQuickToggleMenu *self,
                                                                 const char           *icon_name,
                                                                 const char           *title,
                                                                 const char           *subtitle);
void                  shell_quick_toggle_menu_set_header_gicon  (ShellQuickToggleMenu *self,
                                                                 GIcon                *gicon,
                                                                 const char           *title,
                                                                 const char           *subtitle);
void                  shell_quick_toggle_menu_add_header_suffix (ShellQuickToggleMenu *self,
                                                                 ClutterActor         *actor);

#define SHELL_TYPE_QUICK_SETTINGS_ITEM (shell_quick_settings_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellQuickSettingsItem, shell_quick_settings_item,
                          SHELL, QUICK_SETTINGS_ITEM, StButton)

struct _ShellQuickSettingsItemClass
{
  StButtonClass parent_class;
};

ShellPopupMenuBase *shell_quick_settings_item_get_menu (ShellQuickSettingsItem *self);
void                shell_quick_settings_item_set_menu (ShellQuickSettingsItem *self,
                                                        ShellPopupMenuBase     *menu);

#define SHELL_TYPE_QUICK_TOGGLE (shell_quick_toggle_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellQuickToggle, shell_quick_toggle,
                          SHELL, QUICK_TOGGLE, ShellQuickSettingsItem)

struct _ShellQuickToggleClass
{
  ShellQuickSettingsItemClass parent_class;
};

#define SHELL_TYPE_QUICK_MENU_TOGGLE (shell_quick_menu_toggle_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellQuickMenuToggle, shell_quick_menu_toggle,
                          SHELL, QUICK_MENU_TOGGLE, ShellQuickSettingsItem)

struct _ShellQuickMenuToggleClass
{
  ShellQuickSettingsItemClass parent_class;
};

#define SHELL_TYPE_QUICK_SLIDER (shell_quick_slider_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellQuickSlider, shell_quick_slider,
                          SHELL, QUICK_SLIDER, ShellQuickSettingsItem)

struct _ShellQuickSliderClass
{
  ShellQuickSettingsItemClass parent_class;
};

ShellSlider *shell_quick_slider_get_slider (ShellQuickSlider *self);

#define SHELL_TYPE_QUICK_SETTINGS_MENU (shell_quick_settings_menu_get_type ())
G_DECLARE_FINAL_TYPE (ShellQuickSettingsMenu, shell_quick_settings_menu,
                      SHELL, QUICK_SETTINGS_MENU, ShellPopupMenu)

ShellQuickSettingsMenu *shell_quick_settings_menu_new              (ClutterActor           *source_actor,
                                                                    int                     n_columns);
void                    shell_quick_settings_menu_add_item         (ShellQuickSettingsMenu *self,
                                                                    ClutterActor           *item,
                                                                    int                     column_span);
void                    shell_quick_settings_menu_insert_item_before (ShellQuickSettingsMenu *self,
                                                                      ClutterActor           *item,
                                                                      ClutterActor           *sibling,
                                                                      int                     column_span);
ClutterActor           *shell_quick_settings_menu_get_first_item   (ShellQuickSettingsMenu *self);
ShellQuickSettingsMenu *shell_quick_settings_menu_find_for_actor  (ClutterActor           *actor);

#define SHELL_TYPE_SYSTEM_INDICATOR (shell_system_indicator_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellSystemIndicator, shell_system_indicator,
                          SHELL, SYSTEM_INDICATOR, StBoxLayout)

struct _ShellSystemIndicatorClass
{
  StBoxLayoutClass parent_class;
};

StIcon *shell_system_indicator_add_indicator            (ShellSystemIndicator *self);
void    shell_system_indicator_add_quick_settings_item  (ShellSystemIndicator *self,
                                                         ClutterActor         *item);
GList  *shell_system_indicator_get_quick_settings_items (ShellSystemIndicator *self);

G_END_DECLS
