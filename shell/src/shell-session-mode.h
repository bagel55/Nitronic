/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_SESSION_MODE (shell_session_mode_get_type ())
G_DECLARE_FINAL_TYPE (ShellSessionMode, shell_session_mode, SHELL, SESSION_MODE, GObject)

ShellSessionMode *shell_session_mode_get_default (void);

void        shell_session_mode_push_mode        (ShellSessionMode  *self,
                                                 const char        *mode);
gboolean    shell_session_mode_pop_mode         (ShellSessionMode  *self,
                                                 const char        *mode,
                                                 GError           **error);
void        shell_session_mode_switch_mode      (ShellSessionMode  *self,
                                                 const char        *mode);
const char *shell_session_mode_get_current_mode (ShellSessionMode  *self);

gboolean    shell_session_mode_get_allow_settings (ShellSessionMode *self);
gboolean    shell_session_mode_get_is_locked      (ShellSessionMode *self);
gboolean    shell_session_mode_get_is_greeter     (ShellSessionMode *self);
gboolean    shell_session_mode_get_has_overview   (ShellSessionMode *self);

void        shell_session_mode_list_modes       (void);

G_END_DECLS
