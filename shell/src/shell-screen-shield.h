/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_SCREEN_SHIELD (shell_screen_shield_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenShield, shell_screen_shield, SHELL, SCREEN_SHIELD, GObject)

ShellScreenShield *shell_screen_shield_new                 (void);
gboolean           shell_screen_shield_get_locked          (ShellScreenShield *self);
gboolean           shell_screen_shield_get_active          (ShellScreenShield *self);
gint64             shell_screen_shield_get_activation_time (ShellScreenShield *self);
void               shell_screen_shield_set_auth_blocked    (ShellScreenShield *self,
                                                            gboolean           blocked);
void               shell_screen_shield_lock                (ShellScreenShield *self,
                                                            gboolean           animate);
void               shell_screen_shield_activate            (ShellScreenShield *self,
                                                            gboolean           animate);
void               shell_screen_shield_deactivate          (ShellScreenShield *self,
                                                            gboolean           animate);
void               shell_screen_shield_show_dialog         (ShellScreenShield *self);
void               shell_screen_shield_lock_if_was_locked  (ShellScreenShield *self);

G_END_DECLS
