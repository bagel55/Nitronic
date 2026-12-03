/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_AVATAR (shell_avatar_get_type ())
G_DECLARE_FINAL_TYPE (ShellAvatar, shell_avatar, SHELL, AVATAR, StBin)

ShellAvatar *shell_avatar_new    (GObject *user,
                                  int      icon_size);
void         shell_avatar_update (ShellAvatar *self);

#define SHELL_TYPE_CAPS_LOCK_WARNING (shell_caps_lock_warning_get_type ())
G_DECLARE_FINAL_TYPE (ShellCapsLockWarning, shell_caps_lock_warning, SHELL, CAPS_LOCK_WARNING, StLabel)

ShellCapsLockWarning *shell_caps_lock_warning_new (void);

#define SHELL_TYPE_USER_WIDGET (shell_user_widget_get_type ())
G_DECLARE_FINAL_TYPE (ShellUserWidget, shell_user_widget, SHELL, USER_WIDGET, StBoxLayout)

ShellUserWidget *shell_user_widget_new         (GObject            *user,
                                                ClutterOrientation  orientation);
void             shell_user_widget_hide_avatar (ShellUserWidget *self);
void             shell_user_widget_show_avatar (ShellUserWidget *self);

G_END_DECLS
