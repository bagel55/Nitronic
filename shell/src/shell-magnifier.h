/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_MAGNIFIER (shell_magnifier_get_type ())
G_DECLARE_FINAL_TYPE (ShellMagnifier, shell_magnifier, SHELL, MAGNIFIER, GObject)

ShellMagnifier *shell_magnifier_new        (ClutterActor   *ui_group);
gboolean        shell_magnifier_get_active (ShellMagnifier *self);

G_END_DECLS
