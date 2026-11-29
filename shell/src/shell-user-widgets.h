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

G_END_DECLS
