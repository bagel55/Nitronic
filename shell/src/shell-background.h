/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_BACKGROUND_MANAGER (shell_background_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellBackgroundManager, shell_background_manager,
                      SHELL, BACKGROUND_MANAGER, GObject)

ShellBackgroundManager *shell_background_manager_new                  (ClutterActor           *container,
                                                                       int                     monitor_index);
ClutterActor           *shell_background_manager_get_background_actor (ShellBackgroundManager *self);
void                    shell_background_manager_destroy              (ShellBackgroundManager *self);

ClutterActor *shell_system_background_new (void);

void shell_background_menu_add (ClutterActor *background_actor,
                                ClutterActor *dummy_cursor);

G_END_DECLS
