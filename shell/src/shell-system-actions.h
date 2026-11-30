/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_SYSTEM_ACTION_POWER_OFF        "power-off"
#define SHELL_SYSTEM_ACTION_RESTART          "restart"
#define SHELL_SYSTEM_ACTION_LOCK_SCREEN      "lock-screen"
#define SHELL_SYSTEM_ACTION_LOGOUT           "logout"
#define SHELL_SYSTEM_ACTION_SUSPEND          "suspend"
#define SHELL_SYSTEM_ACTION_SWITCH_USER      "switch-user"
#define SHELL_SYSTEM_ACTION_LOCK_ORIENTATION "lock-orientation"
#define SHELL_SYSTEM_ACTION_SCREENSHOT_UI    "open-screenshot-ui"

#define SHELL_TYPE_SYSTEM_ACTIONS (shell_system_actions_get_type ())
G_DECLARE_FINAL_TYPE (ShellSystemActions, shell_system_actions,
                      SHELL, SYSTEM_ACTIONS, GObject)

ShellSystemActions *shell_system_actions_get_default          (void);

gboolean    shell_system_actions_get_can_power_off        (ShellSystemActions *self);
gboolean    shell_system_actions_get_can_restart          (ShellSystemActions *self);
gboolean    shell_system_actions_get_can_suspend          (ShellSystemActions *self);
gboolean    shell_system_actions_get_can_lock_screen      (ShellSystemActions *self);
gboolean    shell_system_actions_get_can_switch_user      (ShellSystemActions *self);
gboolean    shell_system_actions_get_can_logout           (ShellSystemActions *self);
gboolean    shell_system_actions_get_can_lock_orientation (ShellSystemActions *self);
const char *shell_system_actions_get_orientation_lock_icon (ShellSystemActions *self);

void        shell_system_actions_force_update             (ShellSystemActions *self);

char      **shell_system_actions_get_matching_actions     (ShellSystemActions *self,
                                                           const char * const *terms);
const char *shell_system_actions_get_name                 (ShellSystemActions *self,
                                                           const char         *id);
const char *shell_system_actions_get_icon_name            (ShellSystemActions *self,
                                                           const char         *id);
gboolean    shell_system_actions_activate_action          (ShellSystemActions *self,
                                                           const char         *id);

gboolean    shell_system_actions_activate_power_off       (ShellSystemActions *self);
gboolean    shell_system_actions_activate_restart         (ShellSystemActions *self);
gboolean    shell_system_actions_activate_suspend         (ShellSystemActions *self);
gboolean    shell_system_actions_activate_lock_screen     (ShellSystemActions *self);
gboolean    shell_system_actions_activate_switch_user     (ShellSystemActions *self);
gboolean    shell_system_actions_activate_logout          (ShellSystemActions *self);
gboolean    shell_system_actions_activate_lock_orientation (ShellSystemActions *self);
gboolean    shell_system_actions_activate_screenshot_ui   (ShellSystemActions *self);

G_END_DECLS
