/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

/* Cached access to the user's parental controls (malcontent) */
#define SHELL_TYPE_PARENTAL_CONTROLS (shell_parental_controls_get_type ())
G_DECLARE_FINAL_TYPE (ShellParentalControls, shell_parental_controls,
                      SHELL, PARENTAL_CONTROLS, GObject)

ShellParentalControls *shell_parental_controls_get_default (void);

gboolean shell_parental_controls_get_initialized   (ShellParentalControls *self);
gboolean shell_parental_controls_should_show_app   (ShellParentalControls *self,
                                                    GAppInfo              *app_info);
gboolean shell_parental_controls_app_filter_enabled     (ShellParentalControls *self);
gboolean shell_parental_controls_session_limits_enabled (ShellParentalControls *self);
gboolean shell_parental_controls_get_any_parental_controls_enabled (ShellParentalControls *self);

G_END_DECLS
