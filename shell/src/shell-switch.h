/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_SWITCH (shell_switch_get_type ())
G_DECLARE_FINAL_TYPE (ShellSwitch, shell_switch, SHELL, SWITCH, StWidget)

ShellSwitch *shell_switch_new       (gboolean     state);
gboolean     shell_switch_get_state (ShellSwitch *self);
void         shell_switch_set_state (ShellSwitch *self,
                                     gboolean     state);
void         shell_switch_toggle    (ShellSwitch *self);

G_END_DECLS
