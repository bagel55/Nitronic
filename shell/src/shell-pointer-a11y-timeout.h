/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_POINTER_A11Y_TIMEOUT (shell_pointer_a11y_timeout_get_type ())
G_DECLARE_FINAL_TYPE (ShellPointerA11yTimeout, shell_pointer_a11y_timeout, SHELL, POINTER_A11Y_TIMEOUT, GObject)

ShellPointerA11yTimeout *shell_pointer_a11y_timeout_new (ClutterActor *ui_group);

G_END_DECLS
