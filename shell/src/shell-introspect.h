/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define SHELL_TYPE_INTROSPECT (shell_introspect_get_type ())
G_DECLARE_FINAL_TYPE (ShellIntrospect, shell_introspect, SHELL, INTROSPECT, GObject)

ShellIntrospect *shell_introspect_new (void);

G_END_DECLS
