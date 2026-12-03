/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib-object.h>

#include "shell-message-tray.h"
#include "shell-monitor-labeler.h"
#include "shell-osd-window-manager.h"
#include "shell-panel.h"
#include "shell-screen-shield.h"
#include "shell-screenshot-ui.h"
#include "shell-time-limits-manager.h"
#include "shell-break-manager.h"

G_BEGIN_DECLS

ShellPanel            *shell_main_get_panel               (void);
ShellMessageTray      *shell_main_get_message_tray        (void);
ShellScreenShield     *shell_main_get_screen_shield       (void);
ShellOsdWindowManager *shell_main_get_osd_window_manager  (void);

void                   shell_main_notify                  (const char *message,
                                                           const char *details);
gboolean               shell_main_load_theme              (GError    **error);

G_END_DECLS
