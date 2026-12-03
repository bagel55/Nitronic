/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_SCREEN_TRANSITION (shell_screen_transition_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenTransition, shell_screen_transition,
                      SHELL, SCREEN_TRANSITION, ClutterActor)

ShellScreenTransition *shell_screen_transition_get_default (void);
void                   shell_screen_transition_run         (ShellScreenTransition *self);

G_END_DECLS
