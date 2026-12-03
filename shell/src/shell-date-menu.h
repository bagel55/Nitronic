/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-message-tray.h"
#include "shell-panel-button.h"

G_BEGIN_DECLS

#define SHELL_TYPE_DATE_MENU_BUTTON (shell_date_menu_button_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateMenuButton, shell_date_menu_button,
                      SHELL, DATE_MENU_BUTTON, ShellPanelButton)

ShellDateMenuButton *shell_date_menu_button_new (ShellMessageTray *message_tray);
void                 shell_date_menu_button_close_all (void);

G_END_DECLS
