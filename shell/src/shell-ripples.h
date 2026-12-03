/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_RIPPLES (shell_ripples_get_type ())
G_DECLARE_FINAL_TYPE (ShellRipples, shell_ripples, SHELL, RIPPLES, GObject)

ShellRipples *shell_ripples_new            (float         px,
                                            float         py,
                                            const char   *style_class,
                                            gboolean      animation_required);
void          shell_ripples_add_to         (ShellRipples *self,
                                            ClutterActor *parent);
void          shell_ripples_play_animation (ShellRipples *self,
                                            float         x,
                                            float         y);
void          shell_ripples_destroy        (ShellRipples *self);

G_END_DECLS
