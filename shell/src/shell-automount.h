/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_AUTOMOUNT_MANAGER (shell_automount_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellAutomountManager, shell_automount_manager,
                      SHELL, AUTOMOUNT_MANAGER, GObject)

ShellAutomountManager *shell_automount_manager_new     (void);
void                   shell_automount_manager_enable  (ShellAutomountManager *self);
void                   shell_automount_manager_disable (ShellAutomountManager *self);

#define SHELL_TYPE_AUTORUN_MANAGER (shell_autorun_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellAutorunManager, shell_autorun_manager,
                      SHELL, AUTORUN_MANAGER, GObject)

ShellAutorunManager *shell_autorun_manager_new     (void);
void                 shell_autorun_manager_enable  (ShellAutorunManager *self);
void                 shell_autorun_manager_disable (ShellAutorunManager *self);

G_END_DECLS
