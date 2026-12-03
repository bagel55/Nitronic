/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_WORKSPACE_SWITCHER_POPUP (shell_workspace_switcher_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspaceSwitcherPopup, shell_workspace_switcher_popup,
                      SHELL, WORKSPACE_SWITCHER_POPUP, ClutterActor)

ShellWorkspaceSwitcherPopup *shell_workspace_switcher_popup_new     (ClutterActor                *ui_group);
void                         shell_workspace_switcher_popup_display (ShellWorkspaceSwitcherPopup *self,
                                                                     int                          active_index);

G_END_DECLS
