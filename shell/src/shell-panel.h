/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-brightness-manager.h"
#include "shell-message-tray.h"
#include "shell-panel-autohide.h"
#include "shell-popup-menu.h"

G_BEGIN_DECLS

#define SHELL_TYPE_PANEL (shell_panel_get_type ())
G_DECLARE_FINAL_TYPE (ShellPanel, shell_panel, SHELL, PANEL, StWidget)

ShellPanel         *shell_panel_new                   (ShellMessageTray       *message_tray,
                                                       ShellBrightnessManager *brightness_manager);

ClutterActor       *shell_panel_get_indicator         (ShellPanel             *self,
                                                       const char             *role);
ShellPanelAutohide *shell_panel_get_autohide          (ShellPanel             *self);
ShellPopupMenuManager *shell_panel_get_menu_manager   (ShellPanel             *self);

void                shell_panel_toggle_calendar       (ShellPanel             *self);
void                shell_panel_toggle_quick_settings (ShellPanel             *self);
void                shell_panel_close_calendar        (ShellPanel             *self);
void                shell_panel_close_quick_settings  (ShellPanel             *self);

G_END_DECLS
