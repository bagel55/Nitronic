/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_LOCATE_POINTER (shell_locate_pointer_get_type ())
G_DECLARE_FINAL_TYPE (ShellLocatePointer, shell_locate_pointer, SHELL, LOCATE_POINTER, GObject)

ShellLocatePointer *shell_locate_pointer_new  (ClutterActor       *ui_group);
void                shell_locate_pointer_show (ShellLocatePointer *self);

G_END_DECLS
