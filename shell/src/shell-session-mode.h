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
const char *shell_session_mode_get_current_mode (ShellSessionMode  *self);

gboolean    shell_session_mode_get_allow_settings (ShellSessionMode *self);
gboolean    shell_session_mode_get_is_locked      (ShellSessionMode *self);
gboolean    shell_session_mode_get_is_greeter     (ShellSessionMode *self);
gboolean    shell_session_mode_get_has_overview   (ShellSessionMode *self);
gboolean    shell_session_mode_get_has_windows    (ShellSessionMode *self);
gboolean    shell_session_mode_get_has_workspaces (ShellSessionMode *self);
gboolean    shell_session_mode_get_has_wm_menus   (ShellSessionMode *self);
gboolean    shell_session_mode_get_allow_screencast (ShellSessionMode *self);
const char *shell_session_mode_get_unlock_dialog  (ShellSessionMode *self);

void        shell_session_mode_list_modes       (void);

G_END_DECLS
