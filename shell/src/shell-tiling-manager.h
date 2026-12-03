/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_TILING_MANAGER (shell_tiling_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellTilingManager, shell_tiling_manager, SHELL, TILING_MANAGER, GObject)

ShellTilingManager *shell_tiling_manager_get_default (void);
void                shell_tiling_manager_enable      (ShellTilingManager *self,
                                                      ClutterActor       *ui_group);

G_END_DECLS
