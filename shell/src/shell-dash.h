/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

/* The favorite and running apps at the bottom of the overview */
#define SHELL_TYPE_DASH (shell_dash_get_type ())
G_DECLARE_FINAL_TYPE (ShellDash, shell_dash, SHELL, DASH, StWidget)

ShellDash *shell_dash_new                   (void);
StButton  *shell_dash_get_show_apps_button  (ShellDash *self);
int        shell_dash_get_icon_size         (ShellDash *self);
void       shell_dash_set_max_size          (ShellDash *self,
                                             int        max_width,
                                             int        max_height);

G_END_DECLS
