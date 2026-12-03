/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-app.h"
#include "shell-popup-menu.h"

G_BEGIN_DECLS

/* The menu of an app icon: its windows, actions, pinning, quitting */
#define SHELL_TYPE_APP_MENU (shell_app_menu_get_type ())
G_DECLARE_FINAL_TYPE (ShellAppMenu, shell_app_menu, SHELL, APP_MENU, ShellPopupMenu)

typedef void (*ShellAppMenuLaunchFunc) (gpointer user_data);

ShellAppMenu *shell_app_menu_new     (ClutterActor          *source_actor,
                                      StSide                 side,
                                      gboolean               favorites_section,
                                      gboolean               show_single_windows,
                                      ShellAppMenuLaunchFunc animate_launch,
                                      gpointer               user_data);
void          shell_app_menu_set_app (ShellAppMenu *self,
                                      ShellApp     *app);

G_END_DECLS
