/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_COMPONENT_MANAGER (shell_component_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellComponentManager, shell_component_manager,
                      SHELL, COMPONENT_MANAGER, GObject)

ShellComponentManager *shell_component_manager_new (void);

G_END_DECLS
